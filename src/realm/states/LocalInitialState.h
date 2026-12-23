/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <protocol/server/AccountDataTimes.h>
#include <protocol/server/SetRestStart.h>
#include <protocol/server/Bindpointupdate.h>
#include <protocol/server/TutorialFlags.h>
#include <protocol/server/InitialSpells.h>
#include <protocol/server/ActionButtons.h>
#include <protocol/server/InitializeFactions.h>
#include <protocol/server/LoginSettimespeed.h>
#include <protocol/server/LoginVerifyWorld.h>
#include <protocol/server/UpdateObject.h>

namespace ember::realm::world_enter {

// The walking-only profile has no spellbook, action bar, reputation or
// saved homebind yet. Explicitly initialise those client surfaces rather
// than leave them uninitialised. Use its admitted spawn as temporary bind.
// This is an outbound gameplay sequence, not a character persistence API.
// The generated Ember packet types own the wire formats.
template<class Emit>
bool emit_local_initial_state(const protocol::server::PlayerSpawn& spawn,
    std::uint32_t zone, std::uint32_t time, Emit&& emit) {
    using namespace protocol;
    smsg_login_verify_world verify{};
    if(!server::populate_login_verify(verify.payload, spawn)) {
        return false;
    }
    emit(verify);
    smsg_account_data_times account_data{};
    emit(account_data);
    smsg_set_rest_start rest{};
    emit(rest);
    smsg_bindpointupdate bind{};
    bind->position = verify->position;
    bind->map = spawn.map;
    bind->area = zone;
    emit(bind);
    smsg_tutorial_flags tutorial{};
    emit(tutorial);
    smsg_initial_spells spells{};
    emit(spells);
    smsg_action_buttons actions{};
    emit(actions);
    smsg_initialize_factions factions{};
    // Vanilla reserves 64 reputation slots, including unpopulated slots.
    factions->factions.resize(64);
    emit(factions);
    smsg_login_settimespeed clock{};
    clock->time = time;
    clock->speed = 0.01666667f;
    emit(clock);
    smsg_create_player_object object{};
    object->player = spawn;
    emit(object);
    return true;
}

} // world_enter, realm, ember
