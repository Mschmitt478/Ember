/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#pragma once

#include "../../world/MapPlayerState.h"
#include <protocol/Deserialise.h>
#include <generated/types/MovementInfo.h>
#include <expected>
#include <optional>

namespace ember::realm::world_enter {

// Read the normal generated 5875 movement payload. The restricted solo
// profile has no transports, flying, spline movement or map transfers.
// An ordinary accepted position is always scoped by LocalPlayerEntry.
template<protocol::is_packet Packet, protocol::le_stream Stream>
std::expected<std::optional<map::SpawnPosition>, protocol::StreamResult>
decode_local_movement(Stream& stream) {
    Packet packet;
    if(auto result = protocol::deserialise(packet, stream); !result) {
        return std::unexpected(result);
    }
    const auto& info = packet->info;
    using F = protocol::MovementFlags;
    constexpr auto unsupported = F::on_transport | F::ontransport | F::flying |
                                 F::spline_enabled | F::spline_elevation;
    if((info.flags & unsupported) != F::none) {
        return std::nullopt;
    }
    return map::SpawnPosition{info.position.x, info.position.y, info.position.z, info.orientation};
}

} // world_enter, realm, ember
