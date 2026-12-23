/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "ServiceRunner.h"
#include <shared/utility/LogConfig.h>
#include <fstream>

namespace ember::fusion {

ServiceRunner::ServiceRunner(ServiceContext context, opts::variables_map options)
	: context_(std::move(context))
	, opts_(std::move(options))
	, running_(false)
	, finished_(std::make_shared<std::atomic_bool>(false)) {}

ServiceRunner::ServiceRunner(ServiceRunner&& other) noexcept {
	*this = std::move(other);
}

ServiceRunner& ServiceRunner::operator=(ServiceRunner&& other) noexcept {
	worker_ = std::move(other.worker_);
	context_ = std::move(other.context_);
	opts_ = std::move(other.opts_);
	running_ = other.running_;
	ordered_ = other.ordered_;
	finished_ = std::move(other.finished_);
	other.running_ = false;
	return *this;
}

ServiceRunner::~ServiceRunner() {
	stop();
}

void ServiceRunner::run(bool ordered) {
	running_ = true;
	ordered_ = ordered;
	finished_->store(false);

	// the copies are required to ensure that this object is safe to move
	// after run has already been called
	worker_ = std::jthread([service = context_.service, opts = opts_,
	                       finished = finished_, logger = context_.logger.get()] {
		try {
			service->run(opts);
		} catch(const std::exception& e) {
			SLOG_FATAL(logger, e.what());
		} catch(...) {
			SLOG_FATAL(logger, "Service threw an unknown exception");
		}
		finished->store(true);
	});
}

void ServiceRunner::stop() {
	if(!running_) {
		return;
	}

	if(!finished()) {
		if(ordered_) {
			context_.service->request_stop_when_ready();
		} else {
			context_.service->stop();
		}
	}
	
	if(worker_.joinable()) {
		worker_.join();
	}

	running_ = false;
}

bool ServiceRunner::is_stopped() const {
	return !running_;
}
bool ServiceRunner::startup_ready() const {
	return context_.service->startup_ready();
}

bool ServiceRunner::finished() const {
	return finished_ && finished_->load();
}

const ServiceContext& ServiceRunner::context() const{
	return context_;
}

} // fusion, ember