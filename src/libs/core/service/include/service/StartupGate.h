/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#pragma once

#include <atomic>

namespace ember {

// A one-shot cooperative startup barrier. Stop requested before readiness
// is performed by the service when initialization finishes, not against a
// partially constructed context. Either side may observe both conditions;
// service stop is idempotent.
class StartupGate {
    std::atomic_bool ready_{false};
    std::atomic_bool stop_requested_{false};

public:
    bool publish_ready() {
        ready_.store(true);
        return stop_requested_.load();
    }

    bool request_stop() {
        stop_requested_.store(true);
        return ready_.load();
    }

    bool ready() const { return ready_.load(); }
};

} // ember
