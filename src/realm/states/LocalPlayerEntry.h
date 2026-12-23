/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "../../world/MapPlayerHandoff.h"
#include <shared/database/objects/Character.h>
#include <protocol/server/PlayerSpawn.h>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace ember::realm::world_enter {

// Initial solo profile: one ordinary human warrior, no ghost, rename,
// transfer, character editing, full stat calculation or faction lookup.
// The caller obtains the roster through the existing authenticated RPC.
inline std::optional<Character> select_local_character(std::span<const Character> roster,
    std::uint64_t requested, std::uint32_t account, std::uint32_t realm) {
    if(!requested) {
        return std::nullopt;
    }
    const Character* selected = nullptr;
    for(const auto& row : roster) {
        if(row.id == requested) {
            if(selected || row.account_id != account || row.realm_id != realm) {
                return std::nullopt;
            }
            selected = &row;
        }
    }
    if(!selected) {
        return std::nullopt;
    }
    const auto& row = *selected;
    const auto flags = static_cast<std::uint32_t>(row.flags);
    constexpr auto unavailable = static_cast<std::uint32_t>(Character::Flags::locked_for_transfer) |
                                 static_cast<std::uint32_t>(Character::Flags::ghost) |
                                 static_cast<std::uint32_t>(Character::Flags::rename);
    if((flags & unavailable) || row.race != 1 || row.class_ != 1 || row.gender > 1 ||
       !row.level || row.name.empty() ||
       row.map > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) ||
       !std::isfinite(row.position.x) || !std::isfinite(row.position.y) ||
       !std::isfinite(row.position.z) || !std::isfinite(row.orientation)) {
        return std::nullopt;
    }
    return row;
}

// Owned exclusively by the realm's client state. Dropping it cancels both
// queued and applied work on the map's next tick; no blocking on the realm
// executor. The mailbox is the existing in-process World Service endpoint.
class LocalPlayerEntry {
public:
    enum class Poll { pending, ready, failed };

    LocalPlayerEntry(std::shared_ptr<map::PlayerHandoff> mailbox, Character row)
        : mailbox_(std::move(mailbox)), row_(std::move(row)),
          lease_(std::make_shared<const map::PlayerLease>()),
          entry_(mailbox_->enter_scoped(static_cast<std::int32_t>(row_.map), row_.id,
                 {row_.position.x, row_.position.y, row_.position.z, row_.orientation}, lease_)) {}

    LocalPlayerEntry(LocalPlayerEntry&&) noexcept = default;
    LocalPlayerEntry& operator=(LocalPlayerEntry&&) noexcept = default;
    LocalPlayerEntry(const LocalPlayerEntry&) = delete;
    LocalPlayerEntry& operator=(const LocalPlayerEntry&) = delete;

    [[nodiscard]] Poll poll() {
        if(spawn_) {
            return Poll::ready;
        }
        if(!entry_.valid()) {
            return Poll::failed;
        }
        if(entry_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return Poll::pending;
        }
        auto reply = entry_.get();
        if(reply.status != map::PlayerHandoff::Result::attached || !reply.arrival ||
           reply.arrival->map_id != static_cast<std::int32_t>(row_.map)) {
            lease_.reset();
            return Poll::failed;
        }
        const auto& owned = *reply.arrival;
        // Placeholder health/rage/faction and human appearance only.
        // These are not a general character stat or customization loader.
        const std::uint32_t display = row_.gender == 0 ? 49 : 50;
        protocol::server::PlayerSpawn snapshot{
            row_.id, static_cast<std::uint32_t>(owned.map_id),
            owned.position.x, owned.position.y, owned.position.z, owned.position.orientation,
            100, 100, row_.level, 1, row_.race, row_.class_, row_.gender, 1, display, display
        };
        if(!protocol::server::valid_player_spawn(snapshot)) {
            lease_.reset();
            return Poll::failed;
        }
        spawn_ = snapshot;
        return Poll::ready;
    }

    const protocol::server::PlayerSpawn& spawn() const { return spawn_.value(); }
    const Character& character() const { return row_; }
    bool bound_to(const std::shared_ptr<map::PlayerHandoff>& mailbox) const {
        return mailbox_ == mailbox;
    }

private:
    std::shared_ptr<map::PlayerHandoff> mailbox_;
    Character row_;
    std::shared_ptr<const map::PlayerLease> lease_;
    std::future<map::PlayerHandoff::Reply> entry_;
    std::optional<protocol::server::PlayerSpawn> spawn_;
};

} // world_enter, realm, ember
