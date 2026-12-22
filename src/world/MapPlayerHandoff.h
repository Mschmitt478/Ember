/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "MapPlayerState.h"
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace ember::map {

// Internal executor boundary. Producers only submit requests and obtain a
// result; only the map loop may consume them or touch PlayerState.
class PlayerHandoff {
public:
	enum class Result {
		attached, unknown_map, invalid_character, already_owned,
		detached, not_owned, queue_full, stopped, invalid_position
	};

	explicit PlayerHandoff(std::size_t capacity = 32) : capacity_(capacity) {}

	[[nodiscard]] std::future<Result> enter(std::int32_t map_id, std::uint64_t character_id,
	                                       SpawnPosition position = {}) {
		return enqueue({character_id, map_id, position, {}});
	}

	[[nodiscard]] std::future<Result> leave(std::uint64_t character_id) {
		return enqueue({character_id, std::nullopt, {}, {}});
	}

	// Single consumer. A fixed batch limits work per tick even if producers
	// refill the queue while this batch is executing.
	void apply_pending(PlayerState& players) {
		std::vector<Request> batch;
		{
			std::scoped_lock lock(mutex_);
			batch.swap(pending_);
		}
		for(auto& request : batch) {
			const auto result = request.map_id
				? attach(players, *request.map_id, request.character_id, request.position)
				: (players.detach(request.character_id) ? Result::detached : Result::not_owned);
			request.reply.set_value(result);
		}
	}

	// The consumer calls this after its final tick. No pending or future
	// submission is left waiting on a map loop that will never run again.
	void close() {
		std::vector<Request> abandoned;
		{
			std::scoped_lock lock(mutex_);
			closed_ = true;
			abandoned.swap(pending_);
		}
		for(auto& request : abandoned) {
			request.reply.set_value(Result::stopped);
		}
	}

private:
	struct Request {
		std::uint64_t character_id;
		std::optional<std::int32_t> map_id;
		SpawnPosition position;
		std::promise<Result> reply;
	};

	std::future<Result> enqueue(Request request) {
		auto result = request.reply.get_future();
		std::scoped_lock lock(mutex_);
		if(closed_) {
			request.reply.set_value(Result::stopped);
		} else if(pending_.size() >= capacity_) {
			request.reply.set_value(Result::queue_full);
		} else {
			pending_.push_back(std::move(request));
		}
		return result;
	}

	static Result attach(PlayerState& players, std::int32_t map_id, std::uint64_t character_id,
	                     SpawnPosition position) {
		using Attach = PlayerState::AttachResult;
		switch(players.attach(map_id, character_id, position)) {
			case Attach::attached: return Result::attached;
			case Attach::unknown_map: return Result::unknown_map;
			case Attach::invalid_character: return Result::invalid_character;
			case Attach::already_owned: return Result::already_owned;
			case Attach::invalid_position: return Result::invalid_position;
		}
		std::terminate();
	}

	const std::size_t capacity_;
	std::mutex mutex_;
	std::vector<Request> pending_;
	bool closed_ = false;
};

// Shared by the production map runner and the asset-free handoff probe.
inline void tick_players(PlayerState& players, PlayerHandoff& handoff) {
	handoff.apply_pending(players);
	players.tick();
}

} // map, ember
