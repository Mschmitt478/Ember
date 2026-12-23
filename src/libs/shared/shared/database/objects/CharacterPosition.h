/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace ember::dal {

struct CharacterPosition {
    float x, y, z, orientation;
    bool operator==(const CharacterPosition&) const = default;

    [[nodiscard]] bool finite() const {
        return std::isfinite(x) && std::isfinite(y) &&
               std::isfinite(z) && std::isfinite(orientation);
    }
};

// Compare the exact position from the accepted roster against the row at
// write time. Never write the other fields of the roster snapshot.
struct PositionCheckpoint {
    std::uint64_t character_id;
    std::uint32_t account_id, realm_id, map_id;
    CharacterPosition before, after;

    [[nodiscard]] bool valid() const {
        return character_id && character_id <= std::numeric_limits<std::uint32_t>::max() &&
               account_id && realm_id && map_id <= std::numeric_limits<std::int32_t>::max() &&
               before.finite() && after.finite();
    }
};

} // dal, ember
