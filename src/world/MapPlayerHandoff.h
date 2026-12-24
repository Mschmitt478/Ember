/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "MapPlayerState.h"
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace ember::map {

// Internal executor boundary. Producers only submit requests and obtain a
// result; only the map loop may consume them or touch PlayerState.
class PlayerHandoff {
public:
	enum class Result {
		attached, unknown_map, invalid_character, already_owned,
		detached, not_owned, queue_full, stopped, invalid_position, moved, wrong_map, expired_scope,
		entity_placed, entity_duplicate, entity_invalid, entity_full, entity_retired, entity_missing,
		observed, invalid_radius, entity_activated, entity_already_active, entity_stale,
		entity_too_far, entity_not_interactable, entity_prerequisite, entity_delta
	};

	struct Reply {
		Result status;
		// A detached owner's last state, copied on the map thread. It is not
		// a database save or a guarantee that a later save succeeded.
		std::optional<PlayerState::Player> departure = std::nullopt;
		// Authoritative initial map snapshot, copied before the next tick.
		std::optional<PlayerState::Player> arrival = std::nullopt;
		// Copy of the position actually applied by the map owner.
		std::optional<PlayerState::Player> movement = std::nullopt;
		std::optional<EntityObservation> observation = std::nullopt;
		std::optional<EntitySnapshot> activated = std::nullopt;
		std::optional<EntityViewDelta> delta = std::nullopt;
	};

	explicit PlayerHandoff(std::size_t capacity = 32) : capacity_(capacity) {}

	[[nodiscard]] std::future<Reply> enter(std::int32_t map_id, std::uint64_t character_id,
	                                       SpawnPosition position = {}) {
		return enqueue({Operation::enter, character_id, map_id, position, {}, {}});
	}

	[[nodiscard]] std::future<Reply> move(std::int32_t map_id, std::uint64_t character_id,
	                                      SpawnPosition position) {
		return enqueue({Operation::move, character_id, map_id, position, {}, {}});
	}

	[[nodiscard]] std::future<Reply> leave(std::uint64_t character_id) {
		return enqueue({Operation::leave, character_id, 0, {}, {}, {}});
	}

	[[nodiscard]] std::future<Reply> enter_scoped(std::int32_t map_id, std::uint64_t character_id,
	                                             SpawnPosition position,
	                                             std::weak_ptr<const PlayerLease> scope) {
		return enqueue({Operation::enter, character_id, map_id, position, scope, {}});
	}

	[[nodiscard]] std::future<Reply> move_scoped(std::int32_t map_id, std::uint64_t character_id,
	                                            SpawnPosition position,
	                                            std::weak_ptr<const PlayerLease> scope) {
		return enqueue({Operation::move, character_id, map_id, position, scope, {}});
	}

	[[nodiscard]] std::future<Reply> leave_scoped(std::uint64_t character_id,
	                                             std::weak_ptr<const PlayerLease> scope) {
		return enqueue({Operation::leave, character_id, 0, {}, scope, {}});
	}

	// Trusted in-process world content producer only. No network RPC or
	// user command accepts placement/retirement requests.
	[[nodiscard]] std::future<Reply> place_entity(WorldEntity entity) {
		return enqueue({Operation::place_entity, entity.id, entity.map_id,
		                {entity.position.x,entity.position.y,entity.position.z,0}, {}, {}, entity.kind});
	}

	[[nodiscard]] std::future<Reply> retire_entity(std::uint64_t id) {
		return enqueue({Operation::retire_entity, id, 0, {}, {}, {}});
	}

	[[nodiscard]] std::future<Reply> observe_entities(std::uint64_t character_id, float radius,
	                                                std::weak_ptr<const PlayerLease> scope) {
		return enqueue({Operation::observe_entities, character_id, 0, {}, scope, {}, EntityKind::object, radius});
	}

	[[nodiscard]] std::future<Reply> observe_entity_delta(std::uint64_t character_id, float radius,
		std::weak_ptr<const PlayerLease> scope, bool reset = false) {
		return enqueue({Operation::observe_entity_delta, character_id, 0, {}, scope, {},
						EntityKind::object, radius, {}, reset});
	}

	// The caller presents a handle from a prior observation. Only the live
	// player's authoritative map and position determine whether it can act.
	[[nodiscard]] std::future<Reply> activate_entity(std::uint64_t character_id, EntityHandle target,
	                                                std::weak_ptr<const PlayerLease> scope) {
		return enqueue({Operation::activate_entity, character_id, 0, {}, scope, {}, EntityKind::object, 0.f, target});
	}

	// Single consumer. A fixed batch limits work per tick even if producers
	// refill the queue while this batch is executing.
	void apply_pending(PlayerState& players) {
		std::vector<Request> batch;
		{
			std::scoped_lock lock(mutex_);
			batch.swap(pending_);
		}
		players.reap_expired();
		for(auto& request : batch) {
			request.reply.set_value(apply(players, request));
		}
	}

	// The consumer calls this after its final tick. No pending or future
	// submission is left waiting on a map loop that will never run again.
	void close() {
		std::vector<Request> abandoned;
		{
			std::scoped_lock lock(mutex_);
			closed_ = true;
			abandoned.swap(pending_);
		}
		for(auto& request : abandoned) {
			request.reply.set_value({Result::stopped});
		}
	}

private:
	enum class Operation { enter, move, leave, place_entity, retire_entity, observe_entities, activate_entity, observe_entity_delta };

	struct Request {
		Operation operation;
		std::uint64_t subject_id;
		std::int32_t map_id;
		SpawnPosition position;
		PlayerScope scope;
		std::promise<Reply> reply;
		EntityKind kind = EntityKind::object;
		float radius = 0.f;
		EntityHandle target{};
		bool reset_view = false;
	};

	std::future<Reply> enqueue(Request request) {
		auto result = request.reply.get_future();
		std::scoped_lock lock(mutex_);
		if(closed_) {
			request.reply.set_value({Result::stopped});
		} else if(pending_.size() >= capacity_) {
			request.reply.set_value({Result::queue_full});
		} else {
			pending_.push_back(std::move(request));
		}
		return result;
	}

	static Reply apply(PlayerState& players, const Request& request) {
		switch(request.operation) {
			case Operation::enter: {
				const auto status = attach(players, request.map_id, request.subject_id,
				                           request.position, request.scope);
				return {status, std::nullopt,
				        status == Result::attached ? players.find(request.subject_id) : std::nullopt};
			}
			case Operation::move: {
				using Move = PlayerState::MoveResult;
				switch(players.move(request.map_id, request.subject_id, request.position, request.scope)) {
					case Move::moved: return {Result::moved, std::nullopt, std::nullopt, players.find(request.subject_id)};
					case Move::not_owned: return {Result::not_owned};
					case Move::wrong_map: return {Result::wrong_map};
					case Move::invalid_position: return {Result::invalid_position};
				}
				std::terminate();
			}
			case Operation::leave: {
				const auto departed = players.find(request.subject_id);
				if(!departed || !players.detach(request.subject_id, request.scope)) {
					return {Result::not_owned};
				}
				return {Result::detached, departed};
			}
			case Operation::place_entity: {
				const WorldEntity entity{request.subject_id, request.map_id,
				    {request.position.x,request.position.y,request.position.z}, request.kind};
				using Placement = MapEntityState::Placement;
				switch(players.place_entity(entity)) {
					case Placement::placed: return {Result::entity_placed};
					case Placement::unknown_map: return {Result::unknown_map};
					case Placement::invalid: return {Result::entity_invalid};
					case Placement::duplicate: return {Result::entity_duplicate};
					case Placement::full: return {Result::entity_full};
				}
				std::terminate();
			}
			case Operation::retire_entity:
				return {players.retire_entity(request.subject_id) ? Result::entity_retired : Result::entity_missing};
			case Operation::observe_entities: {
				if(!MapEntityState::valid_radius(request.radius)) { return {Result::invalid_radius}; }
				auto observation = players.observe_entities(request.subject_id, request.radius, request.scope);
				return {observation ? Result::observed : Result::not_owned, std::nullopt,
				        std::nullopt, std::nullopt, std::move(observation)};
			}
			case Operation::observe_entity_delta: {
				if(!MapEntityState::valid_radius(request.radius)) { return {Result::invalid_radius}; }
				auto delta = players.observe_entity_delta(request.subject_id,request.radius,request.scope,request.reset_view);
				return {delta ? Result::entity_delta : Result::not_owned, {}, {}, {}, {}, {}, std::move(delta)};
			}
			case Operation::activate_entity: {
				auto action = players.activate_entity(request.subject_id, request.target, request.scope);
				if(!action) { return {Result::not_owned}; }
				using Activation = MapEntityState::Activation;
				switch(action->status) {
					case Activation::activated: return {Result::entity_activated, {}, {}, {}, {}, std::move(action->entity)};
					case Activation::already_active: return {Result::entity_already_active, {}, {}, {}, {}, std::move(action->entity)};
					case Activation::missing: return {Result::entity_missing};
					case Activation::stale: return {Result::entity_stale};
					case Activation::wrong_map: return {Result::wrong_map};
					case Activation::too_far: return {Result::entity_too_far};
					case Activation::not_interactable: return {Result::entity_not_interactable};
					case Activation::prerequisite: return {Result::entity_prerequisite};
				}
				std::terminate();
			}
		}
		std::terminate();
	}

	static Result attach(PlayerState& players, std::int32_t map_id, std::uint64_t character_id,
	                     SpawnPosition position, PlayerScope scope) {
		using Attach = PlayerState::AttachResult;
		switch(players.attach(map_id, character_id, position, scope)) {
			case Attach::attached: return Result::attached;
			case Attach::unknown_map: return Result::unknown_map;
			case Attach::invalid_character: return Result::invalid_character;
			case Attach::already_owned: return Result::already_owned;
			case Attach::invalid_position: return Result::invalid_position;
			case Attach::expired_scope: return Result::expired_scope;
		}
		std::terminate();
	}

	const std::size_t capacity_;
	std::mutex mutex_;
	std::vector<Request> pending_;
	bool closed_ = false;
};

// Shared by the production map runner and the asset-free handoff probe.
inline void tick_players(PlayerState& players, PlayerHandoff& handoff) {
	handoff.apply_pending(players);
	players.tick();
}

} // map, ember
