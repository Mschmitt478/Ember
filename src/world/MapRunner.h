/*
 * Copyright (c) 2024 - 2025 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <logger/LoggerFwd.h>
#include <atomic>
#include <functional>

namespace ember::map {

class PlayerState;
class PlayerHandoff;

void run(log::Logger& logger, const std::atomic_bool& stop_flag, PlayerState& players, PlayerHandoff& handoff,
         std::function<void()> on_first_tick = {});

} // map, ember