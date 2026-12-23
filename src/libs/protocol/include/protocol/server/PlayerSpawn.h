/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <protocol/types/PackedGuid.h>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace ember::protocol::server {

// A server-owned snapshot for the existing 5875 single-player create-block
// layout. This is deliberately separate from character selection/admission.
// The caller supplies gameplay metadata from its authoritative sources.
struct PlayerSpawn {
    Guid guid;
    std::uint32_t map;
    float x, y, z, orientation;
    std::uint32_t health, max_health, level, faction;
    std::uint8_t race, class_id, gender, power_type;
    std::uint32_t display, native_display;
};

// The old create packet encoded these precise coordinates and appearance.
// Until world ownership is wired to the realm, preserve its demonstration
// identity and fields rather than claiming arbitrary selections are loaded.
inline constexpr PlayerSpawn prototype_player{
    4, 0, std::bit_cast<float>(0xc60bd7cdu), std::bit_cast<float>(0xc3047e35u),
    std::bit_cast<float>(0x42a70ff9u), 0.f,
    100, 100, 1, 1, 1, 1, 1, 1, 50, 50
};

inline bool valid_player_spawn(const PlayerSpawn& player) {
    return player.guid != 0 && player.level != 0 && player.race != 0 &&
           player.class_id != 0 && player.display != 0 && player.native_display != 0 &&
           player.max_health != 0 && player.health <= player.max_health &&
           std::isfinite(player.x) && std::isfinite(player.y) &&
           std::isfinite(player.z) && std::isfinite(player.orientation);
}

// Populate the generated login-verify packet from the *same* snapshot used
// for the create object. Return false before modifying the packet if invalid.
template<class Verify>
bool populate_login_verify(Verify& verify, const PlayerSpawn& player) {
    if(!valid_player_spawn(player)) {
        return false;
    }
    verify.map = player.map;
    verify.position.x = player.x;
    verify.position.y = player.y;
    verify.position.z = player.z;
    verify.orientation = player.orientation;
    return true;
}

// The existing Ember prototype specifies one CREATE_NEW_OBJECT2 block
// with self/living flags, stationary position and a five-word update mask.
// Serialize explicitly in the existing field order, using the normal
// packed GUID encoder and an unpacked GUID in the value block.
// Preserve the legacy movement constants; terrain/speed validation and
// broader update fields are separate future work.
template<class Stream>
bool write_player_create(Stream& stream, const PlayerSpawn& p) {
    if(!valid_player_spawn(p)) {
        return false;
    }
    stream << std::uint32_t{1} << std::uint8_t{0} << std::uint8_t{3};
    stream << PackedGuid(p.guid) << std::uint8_t{4} << std::uint8_t{0x71};
    stream << std::uint32_t{0} << std::uint32_t{0};
    stream << p.x << p.y << p.z << p.orientation;
    stream << std::uint32_t{0};
    stream << 1.f << 8.f << 4.5f << 0.f << 0.f << std::bit_cast<float>(0x40490fdbu);
    stream << std::uint8_t{1} << std::uint8_t{1} << std::uint8_t{0} << std::uint8_t{0};
    stream << std::uint8_t{5};
    constexpr std::array<std::uint32_t, 5> mask{0x10400017u, 0x1cu, 0u, 0u, 0x18u};
    for(const auto word : mask) {
        stream << word;
    }
    stream << p.guid << std::uint32_t{25} << 1.f;
    stream << p.health << p.max_health << p.level << p.faction;
    stream << p.race << p.class_id << p.gender << p.power_type;
    stream << p.display << p.native_display;
    return true;
}

} // server, protocol, ember
