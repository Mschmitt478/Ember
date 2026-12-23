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
#include <memory>
#include <string_view>

namespace {
using namespace std::chrono_literals;
using namespace ember::map;
using Result = PlayerHandoff::Result;

void require(bool condition, std::string_view message) {
    if(!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

PlayerHandoff::Reply expect(std::future<PlayerHandoff::Reply> pending, Result result) {
    require(pending.wait_for(2s) == std::future_status::ready, "map replied");
    auto reply = pending.get();
    require(reply.status == result, "result is correct");
    require(reply.arrival.has_value() == (result == Result::attached), "arrival snapshot only on attach");
    require(reply.departure.has_value() == (result == Result::detached), "departure snapshot only on leave");
    return reply;
}
}

int main() {
    constexpr std::array maps{4242};
    constexpr SpawnPosition spawn{12.5f, -34.25f, 56.75f, 1.25f};
    constexpr SpawnPosition moved{15.5f, -30.25f, 56.75f, 2.f};
    PlayerState players(maps);
    PlayerHandoff mailbox(8);
    auto canceled = std::make_shared<const PlayerLease>();
    auto before = mailbox.enter_scoped(4242, 9201, spawn, canceled);
    canceled.reset();
    require(players.size() == 0, "producer did not mutate map");
    tick_players(players, mailbox);
    expect(std::move(before), Result::expired_scope);
    require(!players.find(9201), "canceled queued enter did not create an owner");

    auto first = std::make_shared<const PlayerLease>();
    const std::weak_ptr<const PlayerLease> stale = first;
    auto second = std::make_shared<const PlayerLease>();
    auto arrive = mailbox.enter_scoped(4242, 9201, spawn, first);
    auto duplicate = mailbox.enter_scoped(4242, 9201, moved, second);
    auto peer = mailbox.enter(4242, 9202, {});
    auto wrong_move = mailbox.move_scoped(4242, 9201, moved, second);
    auto wrong_leave = mailbox.leave_scoped(9201, second);
    auto old_move = mailbox.move(4242, 9201, moved);
    auto old_leave = mailbox.leave(9201);
    tick_players(players, mailbox);
    const auto acknowledged = expect(std::move(arrive), Result::attached);
    require(acknowledged.arrival->position == spawn && acknowledged.arrival->map_id == 4242,
            "arrival confirms authoritative coordinates");
    expect(std::move(duplicate), Result::already_owned);
    expect(std::move(peer), Result::attached);
    expect(std::move(wrong_move), Result::not_owned);
    expect(std::move(wrong_leave), Result::not_owned);
    expect(std::move(old_move), Result::not_owned);
    expect(std::move(old_leave), Result::not_owned);
    require(players.find(9201)->position == spawn, "different caller left owner intact");

    auto motion = mailbox.move_scoped(4242, 9201, moved, first);
    tick_players(players, mailbox);
    expect(std::move(motion), Result::moved);
    require(players.find(9201)->position == moved, "owner moved");

    auto late = mailbox.move_scoped(4242, 9201, {}, first);
    first.reset();  // neither queued motion nor arrival reply may keep this alive
    require(stale.expired(), "map and replies retain no strong ownership");
    auto replace = mailbox.enter_scoped(4242, 9201, spawn, second);
    auto stale_leave = mailbox.leave_scoped(9201, stale);
    tick_players(players, mailbox);
    expect(std::move(late), Result::not_owned);
    expect(std::move(replace), Result::attached);
    expect(std::move(stale_leave), Result::not_owned);
    require(players.find(9201)->position == spawn, "replacement owner intact");
    auto leave = mailbox.leave_scoped(9201, second);
    tick_players(players, mailbox);
    expect(std::move(leave), Result::detached);

    auto third = std::make_shared<const PlayerLease>();
    auto reenter = mailbox.enter_scoped(4242, 9201, spawn, third);
    tick_players(players, mailbox);
    expect(std::move(reenter), Result::attached);
    third.reset();
    tick_players(players, mailbox);
    require(!players.find(9201) && players.find(9202) && players.size() == 1,
            "disconnected owner reaped without a leave, unscoped peer unaffected");

    auto queued = mailbox.enter_scoped(4242, 9201, spawn, second);
    mailbox.close();
    expect(std::move(queued), Result::stopped);
    expect(mailbox.enter_scoped(4242, 9201, spawn, second), Result::stopped);
    std::cout << "PASS: canceled queued entry; authoritative arrival; duplicate and stale requests refused; "
                 "disconnected player reaped and replacement can enter. No client login.\n";
}
