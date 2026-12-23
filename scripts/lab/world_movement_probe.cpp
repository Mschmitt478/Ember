/*
 * Copyright (c) 2026 Ember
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
#include <string_view>
#include <thread>

namespace {
using namespace std::chrono_literals;
using ember::map::PlayerHandoff;
using ember::map::PlayerState;
using ember::map::SpawnPosition;
using Result = PlayerHandoff::Result;

void require(bool ok, std::string_view message) {
    if(!ok) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

PlayerHandoff::Reply receive(std::future<PlayerHandoff::Reply>&& pending, Result expected) {
    require(pending.wait_for(2s) == std::future_status::ready, "map reply ready");
    const auto reply = pending.get();
    require(reply.status == expected, "typed status matches");
    require(reply.departure.has_value() == (expected == Result::detached), "snapshot only on departure");
    require(reply.movement.has_value() == (expected == Result::moved), "movement snapshot only on success");
    return reply;
}
}

int main() {
    constexpr std::array maps{4242, 4244};
    constexpr SpawnPosition spawn{12.5f, -34.25f, 56.75f, 1.25f};
    constexpr SpawnPosition walking{15.5f, -30.25f, 56.75f, 2.0f};
    constexpr SpawnPosition peer{20.f, 40.f, 1.f, 0.f};
    const SpawnPosition invalid{0.f, 0.f, 0.f, std::numeric_limits<float>::infinity()};
    PlayerState state(maps);
    PlayerHandoff mailbox(8);

    auto enter = mailbox.enter(4242, 9201, spawn);
    auto other = mailbox.enter(4244, 9202, peer);
    auto before = mailbox.move(4242, 9999, walking);
    auto move = mailbox.move(4242, 9201, walking);
    auto wrong = mailbox.move(4244, 9201, {});
    auto malformed = mailbox.move(4242, 9201, invalid);
    require(move.wait_for(0s) == std::future_status::timeout && state.size() == 0,
            "submissions cannot mutate state");
    // The producer may wait, but the consumer is a separate owning thread.
    std::jthread first([&] { ember::map::tick_players(state, mailbox); });
    first.join();
    receive(std::move(enter), Result::attached);
    receive(std::move(other), Result::attached);
    receive(std::move(before), Result::not_owned);
    const auto moved = receive(std::move(move), Result::moved);
    require(moved.movement->position == walking && moved.movement->map_id == 4242, "actual applied position");
    receive(std::move(wrong), Result::wrong_map);
    receive(std::move(malformed), Result::invalid_position);
    const auto active = state.find(9201);
    require(active && active->position == walking && active->map_id == 4242 && active->updates == 1,
            "only valid same-map move changes active position, without resetting ticks");
    require(state.find(9202) && state.find(9202)->position == peer, "peer unaffected");
    std::cout << "Character 9201 moved from (12.5, -34.25, 56.75) to (15.5, -30.25, 56.75).\n"
              << "Wrong map, invalid orientation and absent character refused; peer unchanged.\n";

    const SpawnPosition last{16.f, -29.f, 57.f, 2.25f};
    auto ordered = mailbox.move(4242, 9201, last);
    auto leave = mailbox.leave(9201);
    auto absent = mailbox.move(4242, 9201, {});
    auto second_leave = mailbox.leave(9201);
    std::jthread second([&] { ember::map::tick_players(state, mailbox); });
    second.join();
    receive(std::move(ordered), Result::moved);
    const auto departure = receive(std::move(leave), Result::detached).departure.value();
    receive(std::move(absent), Result::not_owned);
    receive(std::move(second_leave), Result::not_owned);
    require(departure.position == last && departure.map_id == 4242 && departure.updates == 1,
            "departure captures final ordered move before ownership removal");
    require(!state.find(9201) && state.find(9202)->updates == 2, "departed owner gone while peer ticks");
    std::cout << "Departure snapshot: map 4242 at (16, -29, 57), orientation 2.25; owner removed.\n";

    auto reenter = mailbox.enter(departure.map_id, 9201, departure.position);
    std::jthread third([&] { ember::map::tick_players(state, mailbox); });
    third.join();
    receive(std::move(reenter), Result::attached);
    const auto restored = state.find(9201);
    require(restored && restored->position == last && restored->updates == 1,
            "reentry uses captured position with a fresh update counter");
    auto pending = mailbox.move(4242, 9201, {});
    mailbox.close();
    receive(std::move(pending), Result::stopped);
    receive(mailbox.move(4242, 9201, {}), Result::stopped);
    require(state.find(9201)->position == last, "shutdown cannot apply pending movement");
    std::cout << "Re-entry restored the captured coordinates; shutdown refused further moves.\n"
              << "PASS: ordered map movement and in-memory departure/re-entry. No client or database persistence.\n";
}
