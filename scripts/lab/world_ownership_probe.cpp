/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <world/MapPlayerState.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {
void require(bool ok, std::string_view message) {
	if(!ok) {
		std::cerr << "FAIL: " << message << '\n';
		std::exit(EXIT_FAILURE);
	}
}
}

int main() {
	using State = ember::map::PlayerState;
	using Result = State::AttachResult;
	constexpr std::int32_t starter = 4242;
	constexpr std::int32_t second = 4244;
	constexpr std::int32_t absent = 4243;
	constexpr std::uint64_t fixture = 7;
	constexpr std::uint64_t peer = 8;
	constexpr std::array maps{starter, second};

	State state(maps);
	require(state.attach(absent, fixture) == Result::unknown_map, "reject unconfigured map");
	require(state.attach(starter, 0) == Result::invalid_character, "reject invalid character");
	require(state.size() == 0 && !state.find(fixture), "rejected enters create no state");
	std::cout << "Unknown map 4243 and invalid character rejected; owned players: 0.\n";

	require(state.attach(starter, fixture) == Result::attached, "attach to configured map");
	require(state.attach(second, peer) == Result::attached, "independently attach a second player");
	require(state.attach(second, fixture) == Result::already_owned, "reject duplicate across maps");
	const auto first = state.find(fixture);
	require(first && first->map_id == starter && first->updates == 0 && state.size() == 2,
	        "retain the first map owner without creating a duplicate");
	std::cout << "Character 7 attached to map 4242; duplicate enter on map 4244 rejected.\n";

	state.tick();
	state.tick();
	const auto updated = state.find(fixture);
	const auto updated_peer = state.find(peer);
	require(updated && updated->updates == 2 && updated_peer && updated_peer->updates == 2,
	        "both owned players receive two real state updates");
	std::cout << "Two state ticks applied to both owned characters.\n";

	require(state.detach(fixture) && !state.detach(fixture) && !state.find(fixture),
	        "detach removes ownership exactly once");
	state.tick();
	const auto retained = state.find(peer);
	require(!state.find(fixture) && state.size() == 1 && retained && retained->updates == 3,
	        "later tick updates only the remaining player");
	require(state.attach(second, fixture) == Result::attached, "a detached character may attach again");
	const auto reentered = state.find(fixture);
	require(reentered && reentered->map_id == second && reentered->updates == 0,
	        "new ownership begins without the previous runtime counter");
	std::cout << "Leave removed character 7; the next tick updated only character 8.\n"
	          << "PASS: in-process ownership, ticks, detach and fresh reattach. No client or RPC.\n";
}
