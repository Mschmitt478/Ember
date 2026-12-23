/*
 * Copyright (c) 2020 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "LocalPlayerEntry.h"
#include <chrono>
#include <cstdint>
#include <optional>

namespace ember::realm::world_enter {

enum class State {
	initiated, waiting_roster, waiting_world, validating_roster, entered, saving_position
};

struct Context {
	State state { State::initiated };
	std::uint64_t character_id {};
	std::uint64_t attempt {};
	std::chrono::steady_clock::time_point deadline {};
	std::optional<LocalPlayerEntry> local_entry;
	bool active_mover = true;
	bool movement_timer = false;
	bool checkpoint_timer = false;
	bool movement_logged = false;
};

} // world_enter, realm, ember