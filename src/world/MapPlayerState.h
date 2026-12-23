/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace ember::map {

struct SpawnPosition {
	float x = 0, y = 0, z = 0, orientation = 0;
	bool operator==(const SpawnPosition&) const = default;
};

// Owned by one world loop. Callers on other executors must hand work off
// to that loop rather than accessing its state directly.
class PlayerState {
public:
	enum class AttachResult { attached, unknown_map, invalid_character, already_owned, invalid_position };
	enum class MoveResult { moved, not_owned, wrong_map, invalid_position };

	struct Player {
		std::int32_t map_id;
		std::uint64_t updates = 0;
		SpawnPosition position;
	};

	explicit PlayerState(std::span<const std::int32_t> maps)
		: maps_(maps.begin(), maps.end()) {}

	[[nodiscard]] AttachResult attach(std::int32_t map_id, std::uint64_t character_id,
	                                  SpawnPosition position = {}) {
		if(!maps_.contains(map_id)) {
			return AttachResult::unknown_map;
		}
		if(character_id == 0) {
			return AttachResult::invalid_character;
		}
		if(!finite_position(position)) {
			return AttachResult::invalid_position;
		}
		const auto inserted = players_.try_emplace(character_id, Player{map_id, 0, position}).second;
		return inserted ? AttachResult::attached : AttachResult::already_owned;
	}

	// Apply a position supplied by a trusted internal caller. This does not
	// implement client movement, speed limits, collision or map transfers.
	[[nodiscard]] MoveResult move(std::int32_t map_id, std::uint64_t character_id,
	                              SpawnPosition position) {
		const auto it = players_.find(character_id);
		if(it == players_.end()) {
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

	[[nodiscard]] bool detach(std::uint64_t character_id) {
		return players_.erase(character_id) != 0;
	}

	[[nodiscard]] std::optional<Player> find(std::uint64_t character_id) const {
		const auto it = players_.find(character_id);
		return it == players_.end() ? std::nullopt : std::optional{it->second};
	}

	[[nodiscard]] std::size_t size() const {
		return players_.size();
	}

	void tick() {
		for(auto& [id, player] : players_) {
			++player.updates;
		}
	}

private:
	static bool finite_position(SpawnPosition position) {
		return std::isfinite(position.x) && std::isfinite(position.y) &&
		       std::isfinite(position.z) && std::isfinite(position.orientation);
	}

	std::unordered_set<std::int32_t> maps_;
	std::unordered_map<std::uint64_t, Player> players_;
};

} // map, ember
