/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <world/MapPlayerHandoff.h>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <semaphore>
#include <string_view>
#include <thread>

namespace {
using namespace std::chrono_literals;
using ember::map::PlayerHandoff;
using Result = PlayerHandoff::Result;

void require(bool condition, std::string_view message) {
	if(!condition) {
		std::cerr << "FAIL: " << message << '\n';
		std::exit(EXIT_FAILURE);
	}
}

void expect(std::future<PlayerHandoff::Reply>&& reply, Result expected, std::string_view message) {
	require(reply.wait_for(3s) == std::future_status::ready, "timed out waiting for map result");
	require(reply.get().status == expected, message);
}
}

int main() {
	constexpr std::array maps{4242, 4244};
	constexpr ember::map::SpawnPosition spawn{12.f, -34.f, 56.f, 1.f};
	PlayerHandoff handoff(4);
	std::binary_semaphore run_phase(0);

	std::jthread map_loop([&] {
		ember::map::PlayerState players(maps);
		run_phase.acquire();
		ember::map::tick_players(players, handoff);
		const auto first = players.find(7);
		const auto peer = players.find(8);
		require(first && first->map_id == 4242 && first->updates == 1 && first->position == spawn && peer &&
		        peer->map_id == 4244 && peer->updates == 1 && players.size() == 2,
		        "only the successful FIFO arrivals became owners and ticked");

		run_phase.acquire();
		ember::map::tick_players(players, handoff);
		const auto reentered = players.find(7);
		const auto retained = players.find(8);
		require(reentered && reentered->map_id == 4244 && reentered->updates == 1 &&
		        retained && retained->updates == 2 && players.size() == 2,
		        "leave/re-entry in FIFO order resets the new owner's update counter");

		run_phase.acquire();
		ember::map::tick_players(players, handoff);
		require(!players.find(9), "non-finite spawn rejected without an owner");
		run_phase.acquire();
		handoff.close();
		require(!players.find(9), "shutdown does not execute canceled work");
	});

	auto first = handoff.enter(4242, 7, spawn);
	auto duplicate = handoff.enter(4244, 7);
	auto missing_map = handoff.enter(4243, 9);
	auto peer = handoff.enter(4244, 8);
	require(first.wait_for(0s) == std::future_status::timeout, "submission alone cannot claim ownership");
	expect(handoff.leave(7), Result::queue_full, "saturated queue rejects a fifth request");
	run_phase.release();
	expect(std::move(first), Result::attached, "attach from producer");
	expect(std::move(duplicate), Result::already_owned, "duplicate does not move the character");
	expect(std::move(missing_map), Result::unknown_map, "unserved map refused");
	expect(std::move(peer), Result::attached, "independent owner attached");

	auto leave = handoff.leave(7);
	auto absent = handoff.leave(7);
	auto reenter = handoff.enter(4244, 7);
	auto invalid = handoff.enter(4242, 0);
	run_phase.release();
	expect(std::move(leave), Result::detached, "first leave removes the owner");
	expect(std::move(absent), Result::not_owned, "second leave has no owner to remove");
	expect(std::move(reenter), Result::attached, "re-entry can choose a different configured map");
	expect(std::move(invalid), Result::invalid_character, "zero character ID rejected");

	auto bad = handoff.enter(4242, 9, {std::numeric_limits<float>::infinity(), 0, 0, 0});
	run_phase.release();
	expect(std::move(bad), Result::invalid_position, "non-finite spawn refused");
	auto canceled = handoff.enter(4242, 9);
	run_phase.release();
	expect(std::move(canceled), Result::stopped, "shutdown resolves queued work");
	map_loop.join();
	expect(handoff.enter(4242, 10), Result::stopped, "closed queue rejects new work");

	std::cout << "Producer queued character 7 and its coordinates; map tick retained the spawn location.\n"
	          << "Duplicate, missing map, invalid ID, non-finite position and full queue rejected.\n"
	          << "Leave and re-entry moved character 7 to map 4244 with fresh state.\n"
	          << "Shutdown canceled pending work and rejected new requests.\n"
	          << "PASS: cross-thread handoff through the map tick. No client or RPC.\n";
}
