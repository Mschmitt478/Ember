/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#include <realm/states/LocalPlayerEntry.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace {
using namespace ember;
using namespace ember::realm::world_enter;
using Poll = LocalPlayerEntry::Poll;

void require(bool ok, std::string_view message) {
    if(!ok) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

Character fixture() {
    Character row{};
    row.name = "Fixtureton";
    row.id = 9201;
    row.account_id = 9101;
    row.realm_id = 1;
    row.race = 1;
    row.class_ = 1;
    row.level = 7;
    row.gender = 0;
    row.map = 4242;
    row.position = {12.5f, -34.25f, 56.75f};
    row.orientation = 1.25f;
    return row;
}
}

int main() {
    const auto row = fixture();
    std::array roster{row};
    require(select_local_character(roster, 9201, 9101, 1).has_value(), "select actual roster row");
    require(!select_local_character(roster, 9201, 9102, 1), "wrong account not selected");
    require(!select_local_character(roster, 9201, 9101, 2), "wrong realm not selected");
    require(!select_local_character(roster, 0, 9101, 1), "zero ID not selected");
    require(!select_local_character(roster, 9202, 9101, 1), "other ID not selected");
    require(!select_local_character(std::array{row,row}, 9201, 9101, 1), "ambiguous row rejected");
    for(const auto flag: {Character::Flags::locked_for_transfer, Character::Flags::ghost, Character::Flags::rename}) {
        roster[0].flags = flag;
        require(!select_local_character(roster, 9201, 9101, 1), "ineligible roster row rejected");
    }
    roster[0] = row;
    roster[0].position.x = std::numeric_limits<float>::quiet_NaN();
    require(!select_local_character(roster, 9201, 9101, 1), "invalid location rejected");
    roster[0] = row;
    roster[0].class_ = 2;
    require(!select_local_character(roster, 9201, 9101, 1), "unsupported class rejected");

    constexpr std::array maps{4242};
    map::PlayerState state(maps);
    auto mailbox = std::make_shared<map::PlayerHandoff>();
    auto selected = select_local_character(std::array{row}, 9201, 9101, 1);
    {
        LocalPlayerEntry entry(mailbox, *selected);
        require(entry.poll() == Poll::pending && !state.find(9201), "no success without map acknowledgment");
        map::tick_players(state, *mailbox);
        require(entry.poll() == Poll::ready, "map approved roster-backed entry");
        const auto& spawn = entry.spawn();
        require(spawn.guid == 9201 && spawn.map == 4242 && spawn.level == 7 &&
                spawn.x == 12.5f && spawn.y == -34.25f && spawn.z == 56.75f &&
                spawn.orientation == 1.25f && spawn.display == 49, "authoritative spawn");
        using Motion = LocalPlayerEntry::Motion;
        constexpr map::SpawnPosition start{12.5f, -34.25f, 56.75f, 1.25f};
        constexpr map::SpawnPosition first{13.f, -34.f, 56.75f, 1.5f};
        constexpr map::SpawnPosition middle{14.f, -33.f, 56.75f, 1.75f};
        constexpr map::SpawnPosition last{15.5f, -30.25f, 56.75f, 2.f};
        require(!entry.queue_position({std::numeric_limits<float>::infinity(), 0, 0, 0}),
                "invalid position rejected");
        require(entry.queue_position(first) && entry.poll_movement() == Motion::pending,
                "submit one ordinary movement");
        require(entry.queue_position(middle) && entry.queue_position(last) &&
                entry.poll_movement() == Motion::pending, "coalesce latest pending position");
        require(state.find(9201)->position == start && entry.accepted_moves() == 0, "no premature movement");
        map::tick_players(state, *mailbox);
        require(entry.poll_movement() == Motion::pending && entry.accepted_moves() == 1 &&
                entry.acknowledged_position() == first, "actual first acknowledgment");
        map::tick_players(state, *mailbox);
        require(entry.poll_movement() == Motion::idle && entry.accepted_moves() == 2 &&
                entry.acknowledged_position() == last && state.find(9201)->position == last,
                "latest position applied and acknowledged");
        LocalPlayerEntry duplicate(mailbox, *selected);
        map::tick_players(state, *mailbox);
        require(duplicate.poll() == Poll::failed && entry.poll() == Poll::ready, "duplicate cannot enter");
        require(!duplicate.queue_position(first), "failed entry cannot move");
        require(entry.queue_position(first) && entry.poll_movement() == Motion::pending,
                "pending movement may be canceled with session");
    }
    map::tick_players(state, *mailbox);
    require(!state.find(9201), "session end reaps map owner");
    {
        LocalPlayerEntry canceled(mailbox, *selected);
        require(canceled.poll() == Poll::pending, "queued entry can be canceled");
    }
    map::tick_players(state, *mailbox);
    require(!state.find(9201), "canceled entry does not strand owner");
    auto absent = row;
    absent.map = 4243;
    LocalPlayerEntry missing(mailbox, absent);
    map::tick_players(state, *mailbox);
    require(missing.poll() == Poll::failed && !state.find(9201), "unserved map not admitted");
    mailbox->close();
    LocalPlayerEntry stopped(mailbox, row);
    require(stopped.poll() == Poll::failed, "closed mailbox cannot admit");
    std::cout << "PASS: scoped normal movement applied the latest coordinate, rejected invalid input and canceled on disconnect.\n";
    std::cout << "PASS: authenticated roster selection helper waits for real map acknowledgment; "
                 "ineligible, duplicate, absent map and canceled entries refused. No network login.\n";
}
