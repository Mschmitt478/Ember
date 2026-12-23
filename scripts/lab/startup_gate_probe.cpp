/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#include <service/StartupGate.h>
#include <barrier>
#include <cstdlib>
#include <iostream>
#include <thread>

int main() {
    ember::StartupGate normal;
    if(normal.ready() || normal.publish_ready() || !normal.ready() || !normal.request_stop()) {
        return EXIT_FAILURE;
    }
    ember::StartupGate canceled;
    if(canceled.request_stop() || canceled.ready() || !canceled.publish_ready() || !canceled.ready()) {
        return EXIT_FAILURE;
    }
    // A stop racing with startup must be observed by at least one side.
    for(int i = 0; i < 100; ++i) {
        ember::StartupGate race;
        std::barrier begin(2);
        bool service_stops = false;
        std::jthread worker([&] {
            begin.arrive_and_wait();
            service_stops = race.publish_ready();
        });
        begin.arrive_and_wait();
        const auto controller_stops = race.request_stop();
        worker.join();
        if(!race.ready() || (!service_stops && !controller_stops)) {
            return EXIT_FAILURE;
        }
    }
    std::cout << "PASS: startup readiness, early cancellation and simultaneous stop cannot lose the stop request.\n";
    return EXIT_SUCCESS;
}
