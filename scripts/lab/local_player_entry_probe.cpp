/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#include <realm/states/LocalPlayerEntry.h>
#include <array>
#include <atomic>
#include <future>
#include <thread>
#include <chrono>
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
        require(entry.confirms_roster(row), "current roster confirmed under map lease");
        auto changed_row = row;
        changed_row.account_id++;
        require(!entry.confirms_roster(changed_row), "different owner cannot validate roster");
        changed_row = row;
        changed_row.flags = Character::Flags::ghost;
        require(!entry.confirms_roster(changed_row), "changed eligibility cannot validate roster");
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
    // Explicit logout drains the already-submitted movement and does not
    // advertise success before a real write result. A disconnected owner's
    // pending write retains the map lease until the backend finishes.
    using namespace std::chrono_literals;
    using Logout = LocalPlayerEntry::Logout;
    using Motion = LocalPlayerEntry::Motion;
    std::promise<void> started, unblock;
    auto entered_writer = started.get_future();
    auto proceed = unblock.get_future();
    std::atomic_uint writes = 0;
    dal::PositionCheckpoint recorded{};
    auto writer = std::make_shared<map::LocalPositionWriter>([&](const auto& checkpoint) {
        recorded = checkpoint;
        ++writes;
        started.set_value();
        proceed.wait();
        return true;
    });
    {
        LocalPlayerEntry entry(mailbox, row);
        map::tick_players(state, *mailbox);
        require(entry.poll() == Poll::ready, "logout fixture admitted");
        require(entry.queue_position({13, -33, 57, 1.5f}) &&
                entry.poll_movement() == Motion::pending, "logout drains movement in flight");
        require(entry.queue_position({15.5f, -30.25f, 56.75f, 2.f}), "queue final position");
        entry.begin_logout();
        require(!entry.queue_position({99,99,99,0}), "logout freezes new input");
        require(entry.poll_logout(writer) == Logout::pending && writes == 0,
                "no position save before map ack");
        map::tick_players(state, *mailbox);
        require(entry.poll_logout(writer) == Logout::pending && writes == 0, "final queued input not yet acknowledged");
        map::tick_players(state, *mailbox);
        require(entry.poll_logout(writer) == Logout::pending, "database writer receives final acknowledgment");
        require(entered_writer.wait_for(2s) == std::future_status::ready, "writer invoked");
        require(recorded.character_id == row.id && recorded.account_id == row.account_id &&
                recorded.realm_id == row.realm_id && recorded.map_id == row.map &&
                recorded.before == dal::CharacterPosition{12.5f,-34.25f,56.75f,1.25f} &&
                recorded.after == dal::CharacterPosition{15.5f,-30.25f,56.75f,2.f},
                "scoped checkpoint matches the authoritative map acknowledgment");
        require(entry.poll_logout(writer) == Logout::pending, "not logged out while DB blocked");
        require(!entry.checkpoint_on_disconnect(writer).valid(), "in-flight logout is not resubmitted");
    }
    map::tick_players(state, *mailbox);
    require(state.find(row.id).has_value(), "disconnected pending save retains map lease");
    {
        LocalPlayerEntry replacement(mailbox, row);
        map::tick_players(state, *mailbox);
        require(replacement.poll() == Poll::failed, "replacement owner cannot race pending save");
    }
    unblock.set_value();
    writer->close();
    map::tick_players(state, *mailbox);
    require(!state.find(row.id) && writes == 1, "save drains once then releases disconnected owner");
    auto lease = std::make_shared<const map::PlayerLease>();
    require(writer->submit(recorded, lease).get() == map::LocalPositionWriter::Result::stopped,
            "stale writer closed");
    auto conflicting_writer = std::make_shared<map::LocalPositionWriter>([](const auto&) { return false; });
    {
        LocalPlayerEntry entry(mailbox, row);
        map::tick_players(state, *mailbox);
        require(entry.poll() == Poll::ready, "conflicting save admitted");
        require(entry.queue_position({17, -30, 57, 2.f}), "move before conflict");
        entry.begin_logout();
        require(entry.poll_logout(conflicting_writer) == Logout::pending, "queue movement");
        map::tick_players(state, *mailbox);
        require(entry.poll_logout(conflicting_writer) == Logout::pending, "queue scoped save");
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        Logout result;
        do {
            result = entry.poll_logout(conflicting_writer);
            if(result == Logout::pending) {
                std::this_thread::sleep_for(1ms);
            }
        } while(result == Logout::pending && std::chrono::steady_clock::now() < deadline);
        require(result == Logout::failed && entry.poll_logout(conflicting_writer) == Logout::failed,
                "failed DB result never announces successful logout or retries");
        require(!entry.checkpoint_on_disconnect(conflicting_writer).valid(), "failed logout is not retried on disconnect");
    }
    conflicting_writer->close();
    map::tick_players(state, *mailbox);
    require(!state.find(row.id), "failed save allows clean session release");
    std::cout << "PASS: explicit logout drains queued movement, waits for save result, refuses stale owner and reports conflict.\n";
    // Unexpected disconnection saves the acknowledged position only; the
    // queued next coordinate must not be written before map acknowledgment.
    std::promise<void> disconnect_started, release_disconnect;
    auto disconnect_entered = disconnect_started.get_future();
    auto disconnect_proceed = release_disconnect.get_future();
    dal::PositionCheckpoint disconnected{};
    auto disconnect_writer = std::make_shared<map::LocalPositionWriter>([&](const auto& checkpoint) {
        disconnected = checkpoint;
        disconnect_started.set_value();
        disconnect_proceed.wait();
        return true;
    });
    std::future<map::LocalPositionWriter::Result> disconnected_save;
    {
        LocalPlayerEntry entry(mailbox, row);
        map::tick_players(state, *mailbox);
        require(entry.poll() == Poll::ready, "disconnect fixture admitted");
        require(entry.queue_position({19,-29,57,2}) && entry.poll_movement() == Motion::pending,
                "disconnect fixture motion submitted");
        map::tick_players(state, *mailbox);
        require(entry.poll_movement() == Motion::idle, "disconnect fixture motion acknowledged");
        require(entry.queue_position({99,99,99,0}) && entry.poll_movement() == Motion::pending,
                "unacknowledged movement not yet applied");
        disconnected_save = entry.checkpoint_on_disconnect(disconnect_writer);
        require(disconnected_save.valid(), "disconnect schedules a write");
        require(!entry.checkpoint_on_disconnect(disconnect_writer).valid(), "no duplicate disconnect write");
        require(!entry.queue_position({5,5,5,0}), "disconnect freezes input");
        require(disconnect_entered.wait_for(2s) == std::future_status::ready, "disconnect backend invoked");
        require(disconnected.before == dal::CharacterPosition{12.5f,-34.25f,56.75f,1.25f} &&
                disconnected.after == dal::CharacterPosition{19,-29,57,2},
                "disconnect writes last observed acknowledgment only");
    }
    {
        LocalPlayerEntry replacement(mailbox, row);
        map::tick_players(state, *mailbox);
        require(replacement.poll() == Poll::failed, "replacement blocked by disconnect write lease");
    }
    release_disconnect.set_value();
    require(disconnected_save.wait_for(2s) == std::future_status::ready &&
            disconnected_save.get() == map::LocalPositionWriter::Result::saved, "disconnect checkpoint committed");
    disconnect_writer->close();
    map::tick_players(state, *mailbox);
    require(!state.find(row.id), "disconnect write releases owner");
    // A roster fetched during an older session's pending write can be
    // stale even if its map attach happened after that write completed.
    auto committed = row;
    committed.position = {disconnected.after.x,disconnected.after.y,disconnected.after.z};
    committed.orientation = disconnected.after.orientation;
    {
        LocalPlayerEntry stale(mailbox, row);
        map::tick_players(state, *mailbox);
        require(stale.poll() == Poll::ready, "stale pre-write row may acquire map after write completes");
        require(!stale.confirms_roster(committed), "fresh roster rejects stale pre-write spawn");
    }
    map::tick_players(state, *mailbox);
    {
        LocalPlayerEntry fresh(mailbox, committed);
        map::tick_players(state, *mailbox);
        require(fresh.poll() == Poll::ready && fresh.confirms_roster(committed), "fresh retry admits exact committed position");
    }
    map::tick_players(state, *mailbox);
    std::cout << "PASS: reconnect revalidation rejects a stale pre-write roster; fresh retry restores committed position.\n";
    std::cout << "PASS: disconnect checkpoints only observed movement, fences replacement during write, and releases ownership.\n";
    using Checkpoint = LocalPlayerEntry::Checkpoint;
    std::promise<void> periodic_started, release_periodic;
    auto periodic_entered = periodic_started.get_future();
    auto periodic_proceed = release_periodic.get_future();
    std::vector<dal::PositionCheckpoint> periodic_writes;
    auto periodic_writer = std::make_shared<map::LocalPositionWriter>([&](const auto& cp) {
        periodic_writes.push_back(cp);
        if(periodic_writes.size() == 1) {
            periodic_started.set_value();
            periodic_proceed.wait();
        }
        return true;
    });
    {
        LocalPlayerEntry entry(mailbox, row);
        map::tick_players(state, *mailbox);
        require(entry.poll() == Poll::ready, "periodic fixture admitted");
        const auto due = std::chrono::steady_clock::now() + LocalPlayerEntry::checkpoint_interval + 1s;
        require(entry.poll_checkpoint(periodic_writer, due) == Checkpoint::idle,
                "clean idle character never writes");
        require(entry.queue_position({20,-20,57,2}) && entry.poll_movement() == Motion::pending,
                "periodic motion submitted");
        map::tick_players(state, *mailbox);
        require(entry.poll_movement() == Motion::idle, "periodic motion acknowledged");
        require(entry.poll_checkpoint(periodic_writer) == Checkpoint::deferred && entry.checkpoint_pending_or_dirty(),
                "dirty character waits for interval");
        require(entry.poll_checkpoint(periodic_writer, due) == Checkpoint::pending &&
                periodic_entered.wait_for(2s) == std::future_status::ready, "due dirty snapshot reaches backend");
        require(entry.poll_checkpoint(periodic_writer, due + 1s) == Checkpoint::pending,
                "no overlapping periodic write");
        require(entry.queue_position({21,-19,57,2.5f}) && entry.poll_movement() == Motion::pending,
                "movement during a pending periodic save remains available");
        map::tick_players(state, *mailbox);
        require(entry.poll_movement() == Motion::idle, "newer position acknowledged during save");
        entry.begin_logout();
        require(entry.poll_logout(periodic_writer) == Logout::pending, "logout waits for periodic baseline");
        release_periodic.set_value();
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        auto logged_out = entry.poll_logout(periodic_writer);
        while(logged_out == Logout::pending && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
            logged_out = entry.poll_logout(periodic_writer);
        }
        require(logged_out == Logout::saved, "logout saves final dirty position after periodic commit");
    }
    periodic_writer->close();
    map::tick_players(state, *mailbox);
    require(periodic_writes.size() == 2 &&
            periodic_writes[0].before == dal::CharacterPosition{12.5f,-34.25f,56.75f,1.25f} &&
            periodic_writes[0].after == dal::CharacterPosition{20,-20,57,2} &&
            periodic_writes[1].before == periodic_writes[0].after &&
            periodic_writes[1].after == dal::CharacterPosition{21,-19,57,2.5f},
            "periodic write advances CAS baseline for explicit logout");
    std::cout << "PASS: periodic checkpoint is dirty-only and interval-bounded; logout waits and uses its committed baseline.\n";
    auto refused_periodic = std::make_shared<map::LocalPositionWriter>([](const auto&) { return false; });
    {
        LocalPlayerEntry entry(mailbox, row);
        map::tick_players(state, *mailbox);
        require(entry.poll() == Poll::ready, "failed periodic fixture admitted");
        require(entry.queue_position({20,-20,57,2}) && entry.poll_movement() == Motion::pending,
                "failed periodic fixture movement queued");
        map::tick_players(state, *mailbox);
        require(entry.poll_movement() == Motion::idle, "failed periodic fixture movement acknowledged");
        const auto due = std::chrono::steady_clock::now() + LocalPlayerEntry::checkpoint_interval + 1s;
        require(entry.poll_checkpoint(refused_periodic, due) == Checkpoint::pending, "failed write submitted");
        refused_periodic->close();
        require(entry.poll_checkpoint(refused_periodic, due) == Checkpoint::failed,
                "periodic conflict reported rather than claiming save");
        entry.begin_logout();
        require(entry.poll_logout(refused_periodic) == Logout::failed &&
                !entry.checkpoint_on_disconnect(refused_periodic).valid(),
                "uncertain periodic baseline must not be reused on logout or disconnect");
    }
    map::tick_players(state, *mailbox);
    std::cout << "PASS: failed periodic checkpoint never advances baseline or reports logout success.\n";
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
