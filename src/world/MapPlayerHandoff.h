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
		detached, not_owned, queue_full, stopped, invalid_position, moved, wrong_map, expired_scope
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
	enum class Operation { enter, move, leave };

	struct Request {
		Operation operation;
		std::uint64_t character_id;
		std::int32_t map_id;
		SpawnPosition position;
		PlayerScope scope;
		std::promise<Reply> reply;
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
				const auto status = attach(players, request.map_id, request.character_id,
				                           request.position, request.scope);
				return {status, std::nullopt,
				        status == Result::attached ? players.find(request.character_id) : std::nullopt};
			}
			case Operation::move: {
				using Move = PlayerState::MoveResult;
				switch(players.move(request.map_id, request.character_id, request.position, request.scope)) {
					case Move::moved: return {Result::moved, std::nullopt, std::nullopt, players.find(request.character_id)};
					case Move::not_owned: return {Result::not_owned};
					case Move::wrong_map: return {Result::wrong_map};
					case Move::invalid_position: return {Result::invalid_position};
				}
				std::terminate();
			}
			case Operation::leave: {
				const auto departed = players.find(request.character_id);
				if(!departed || !players.detach(request.character_id, request.scope)) {
					return {Result::not_owned};
				}
				return {Result::detached, departed};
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
