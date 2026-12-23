/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#include <world/LocalWorldBridge.h>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {
using namespace std::chrono_literals;
using namespace ember::map;
using Result = PlayerHandoff::Result;
void require(bool ok, std::string_view detail) {
    if(!ok) {
        std::cerr << "FAIL: " << detail << '\n';
        std::exit(EXIT_FAILURE);
    }
}

PlayerHandoff::Reply receive(std::future<PlayerHandoff::Reply> result, Result expected) {
    require(result.wait_for(2s) == std::future_status::ready, "mailbox replied");
    auto reply = result.get();
    require(reply.status == expected, "typed mailbox outcome");
    return reply;
}
}

int main() {
    LocalWorldBridge bridge;
    require(!bridge.acquire(), "unstarted world unavailable");
    auto mailbox = std::make_shared<PlayerHandoff>();
    auto binding = bridge.publish(mailbox);
    require(binding && bridge.acquire() == mailbox, "world published its mailbox");
    require(!bridge.publish(std::make_shared<PlayerHandoff>()), "second world cannot replace active owner");
    constexpr std::array maps{4242};
    PlayerState players(maps);
    constexpr SpawnPosition start{12.5f,-34.25f,56.75f,1.25f};
    auto producer = bridge.acquire();
    auto enter = producer->enter(4242, 9201, start);
    require(enter.wait_for(0s) == std::future_status::timeout, "producer cannot attach directly");
    tick_players(players, *mailbox);
    receive(std::move(enter), Result::attached);
    require(players.find(9201)->position == start, "map owns the arrival");

    auto pending = producer->move(4242, 9201, {});
    binding.reset();
    receive(std::move(pending), Result::stopped);
    require(!bridge.acquire(), "world removal withdraws the advertised mailbox");
    receive(producer->enter(4242, 9202, start), Result::stopped);
    auto replacement = std::make_shared<PlayerHandoff>();
    auto new_binding = bridge.publish(replacement);
    require(new_binding && bridge.acquire() == replacement, "replacement world has a fresh mailbox");
    receive(producer->leave(9201), Result::stopped);
    auto new_enter = replacement->enter(4242, 9203, start);
    PlayerState new_world(maps);
    tick_players(new_world, *replacement);
    receive(std::move(new_enter), Result::attached);
    require(new_world.size() == 1 && !new_world.find(9201), "stale owner never leaked to replacement");
    std::cout << "PASS: local world bridge publishes, withdraws and isolates old generations. No network.\n";
}
