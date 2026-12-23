/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <service/Config.h>
#include <service/StartupGate.h>
#include <boost/program_options/variables_map.hpp>
#include <memory>

namespace ember {

namespace map { class LocalWorldBridge; }

class Service {
	StartupGate startup_;

protected:
	// Invoke only after the service's required listeners/handlers are ready.
	void mark_startup_ready() {
		if(startup_.publish_ready()) {
			stop();
		}
	}

public:
	Service() = default;
	virtual ~Service() = default;

	virtual int run(const boost::program_options::variables_map&) = 0;
	virtual void stop() = 0;

	bool startup_ready() const { return startup_.ready(); }
	void request_stop_when_ready() {
		if(startup_.request_stop()) {
			stop();
		}
	}

	// Optional in-process dependency, supplied only by an opted-in Fusion.
	virtual void set_local_world_bridge(std::shared_ptr<map::LocalWorldBridge>) {}
};

} // ember