/*
 * Copyright (c) 2024 - 2025 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "MapRunner.h"
#include "MapPlayerHandoff.h"
#include "Watchdog.h"
#include <logger/Logger.h>
#include <shared/utility/Timing.h>
#include <chrono>
#include <source_location>
#include <thread>

using namespace std::chrono_literals;

namespace ember::map {

const auto UPDATE_FREQUENCY = 60.0;
const auto TARGET_UPDATE_TIME { 1000ms / UPDATE_FREQUENCY };
const auto TIME_PERIOD = 1ms;
const auto WATCHDOG_PERIOD = 120s;

/* 
 * We can't always guarantee the update rate on a server and may
 * wish to slow it down as required. The update counter records
 * observed ticks, not elapsed time or simulated movement.
 * 
 * A monotonic clock is being used as we don't want any changes in
 * system time (e.g. DST) to impact the game logic.
 */
void run(log::Logger& log, const std::atomic_bool& stop_flag, PlayerState& players, PlayerHandoff& handoff,
         std::function<void()> on_first_tick) {
	LOG_TRACE(log, log_func);

	const utility::ScopedTimerPeriod timer_guard(TIME_PERIOD);

	/*
	 * If we can't increase timer resolution, the worst that happens
	 * is that timers/sleep may overshoot and cause a drop in update
	 * rate. No elapsed-time game logic is implemented here yet.
	 */
	if(!timer_guard.success()) {
		const auto src = std::source_location::current();
		LOG_ERROR(log, "{}:{} - failed to set time period", src.file_name(), src.line());
	}

	Watchdog watchdog(WATCHDOG_PERIOD, log);

	bool first_tick = true;

	while(!stop_flag.load(std::memory_order_relaxed)) {
		const auto begin = std::chrono::steady_clock::now();
		tick_players(players, handoff);
		watchdog.notify();

		if(first_tick) {
			SLOG_INFO(log, "World map loop completed its first tick");
			first_tick = false;
			if(on_first_tick) {
				on_first_tick();
			}
		}

		const auto end = std::chrono::steady_clock::now();
		const auto update_time = end - begin;

		/*
		 * If we've finished updating but still have time to spare, we'll
		 * sleep to use the rest of it up. We should have decent enough
		 * timer resolution for this to be accurate enough and if not,
		 * too bad, because platform-specific APIs run at the same resolution
		 * 
		 * Chrome, Firefox and so on pretty much do things the same way.
		 */
		if(update_time < TARGET_UPDATE_TIME) {
			std::this_thread::sleep_for(TARGET_UPDATE_TIME - update_time);
		}
	}
	handoff.close();
}

} // map, ember