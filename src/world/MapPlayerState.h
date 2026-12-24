/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "MapEntityState.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ember::map {

struct SpawnPosition {
	float x = 0, y = 0, z = 0, orientation = 0;
	bool operator==(const SpawnPosition&) const = default;
};

// An ordinary gameplay lifetime marker. The client owns the strong reference;
// the map and queued work never extend that lifetime. It is not authentication.
struct PlayerLease {};
using PlayerScope = std::optional<std::weak_ptr<const PlayerLease>>;

// Owned by one world loop. Callers on other executors must hand work off
// to that loop rather than accessing its state directly.
class PlayerState {
public:
	enum class AttachResult { attached, unknown_map, invalid_character, already_owned, invalid_position, expired_scope };
	enum class MoveResult { moved, not_owned, wrong_map, invalid_position };

	struct Player {
		std::int32_t map_id;
		std::uint64_t updates = 0;
		SpawnPosition position;
		PlayerScope scope = std::nullopt;
	};

	explicit PlayerState(std::span<const std::int32_t> maps)
		: maps_(maps.begin(), maps.end()), entities_(maps) {}

	[[nodiscard]] AttachResult attach(std::int32_t map_id, std::uint64_t character_id,
	                                  SpawnPosition position = {}, PlayerScope scope = {}) {
		if(scope && scope->expired()) {
			return AttachResult::expired_scope;
		}
		if(!maps_.contains(map_id)) {
			return AttachResult::unknown_map;
		}
		if(character_id == 0) {
			return AttachResult::invalid_character;
		}
		if(!finite_position(position)) {
			return AttachResult::invalid_position;
		}
		// A previously queued session may disappear within this same batch.
		if(const auto it = players_.find(character_id);
		   it != players_.end() && it->second.scope && it->second.scope->expired()) {
			view_cursors_.erase(character_id);
			players_.erase(it);
		}
		const auto inserted = players_.try_emplace(character_id, Player{map_id, 0, position, scope}).second;
		return inserted ? AttachResult::attached : AttachResult::already_owned;
	}

	// Apply a position supplied by a trusted internal caller. This does not
	// implement client movement, speed limits, collision or map transfers.
	[[nodiscard]] MoveResult move(std::int32_t map_id, std::uint64_t character_id,
	                              SpawnPosition position, PlayerScope scope = {}) {
		const auto it = players_.find(character_id);
		if(it == players_.end() || !same_scope(it->second.scope, scope)) {
			return MoveResult::not_owned;
		}
		if(it->second.map_id != map_id) {
			return MoveResult::wrong_map;
		}
		if(!finite_position(position)) {
			return MoveResult::invalid_position;
		}
		it->second.position = position;
		return MoveResult::moved;
	}

	[[nodiscard]] bool detach(std::uint64_t character_id, PlayerScope scope = {}) {
		const auto it = players_.find(character_id);
		if(it == players_.end() || !same_scope(it->second.scope, scope)) {
			return false;
		}
		view_cursors_.erase(character_id);
		players_.erase(it);
		return true;
	}

	[[nodiscard]] MapEntityState::Placement place_entity(const WorldEntity& entity) { return entities_.place(entity); }
	[[nodiscard]] bool configure_objective(const ObjectiveDefinition& objective) { return entities_.configure_objective(objective); }
	[[nodiscard]] bool retire_entity(std::uint64_t id) { return entities_.retire(id); }

	// Only a live scoped owner can observe entities. The map state selects
	// map and origin from the player's authoritative position, not the caller.
	[[nodiscard]] std::optional<EntityObservation> observe_entities(std::uint64_t character_id,
		float radius, PlayerScope scope) const {
		const auto it = players_.find(character_id);
		if(it == players_.end() || !scope || !same_scope(it->second.scope, scope) ||
		   !MapEntityState::valid_radius(radius)) {
			return std::nullopt;
		}
		const auto& position = it->second.position;
		return entities_.nearby(it->second.map_id, {position.x,position.y,position.z}, radius);
	}

	// One trusted process-local view stream per admitted player lifetime.
	// The baseline is map-owned, not supplied by the observer. A radius
	// change or explicit resync returns a full reset. Failed requests never
	// advance the baseline. No external protocol or consumer is implied.
	[[nodiscard]] std::optional<EntityViewDelta> observe_entity_delta(std::uint64_t character_id,
		float radius, PlayerScope scope, bool reset = false) {
		auto current = observe_entities(character_id,radius,scope);
		if(!current) { return std::nullopt; }
		const auto it = view_cursors_.find(character_id);
		const auto* prior = !reset && it != view_cursors_.end() && it->second.radius == radius
			? &it->second.observation : nullptr;
		auto delta = project_entity_view(prior,*current);
		view_cursors_.insert_or_assign(character_id, ViewCursor{radius,std::move(*current)});
		return delta;
	}

	[[nodiscard]] std::optional<MapEntityState::ActivationReply> activate_entity(std::uint64_t character_id,
		EntityHandle target, PlayerScope scope) {
		const auto it = players_.find(character_id);
		if(it == players_.end() || !scope || !same_scope(it->second.scope, scope)) {
			return std::nullopt;
		}
		const auto& position = it->second.position;
		return entities_.activate(it->second.map_id, {position.x,position.y,position.z}, target);
	}

	[[nodiscard]] std::optional<Player> find(std::uint64_t character_id) const {
		const auto it = players_.find(character_id);
		return it == players_.end() ? std::nullopt : std::optional{it->second};
	}

	[[nodiscard]] std::size_t size() const {
		return players_.size();
	}

	void reap_expired() {
		std::erase_if(players_, [this](const auto& entry) {
			const auto& scope = entry.second.scope;
			if(!scope || !scope->expired()) { return false; }
			view_cursors_.erase(entry.first);
			return true;
		});
	}

	void tick() {
		reap_expired();
		for(auto& [id, player] : players_) {
			++player.updates;
		}
	}

private:
	static bool same_scope(const PlayerScope& owner, const PlayerScope& caller) {
		if(!owner || !caller) {
			return !owner && !caller;
		}
		return !owner->expired() && !caller->expired() &&
		       !owner->owner_before(*caller) && !caller->owner_before(*owner);
	}

	static bool finite_position(SpawnPosition position) {
		return std::isfinite(position.x) && std::isfinite(position.y) &&
		       std::isfinite(position.z) && std::isfinite(position.orientation);
	}

	struct ViewCursor { float radius; EntityObservation observation; };
	std::unordered_map<std::uint64_t, ViewCursor> view_cursors_;
	std::unordered_set<std::int32_t> maps_;
	std::unordered_map<std::uint64_t, Player> players_;
	MapEntityState entities_;
};

} // map, ember
