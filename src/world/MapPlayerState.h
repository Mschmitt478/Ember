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
		if(!std::isfinite(position.x) || !std::isfinite(position.y) ||
		   !std::isfinite(position.z) || !std::isfinite(position.orientation)) {
			return AttachResult::invalid_position;
		}
		const auto inserted = players_.try_emplace(character_id, Player{map_id, 0, position}).second;
		return inserted ? AttachResult::attached : AttachResult::already_owned;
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
	std::unordered_set<std::int32_t> maps_;
	std::unordered_map<std::uint64_t, Player> players_;
};

} // map, ember
