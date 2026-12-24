/*
 * Copyright (c) 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "../../world/MapPlayerHandoff.h"
#include "../../world/LocalPositionWriter.h"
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
    enum class Motion { idle, pending, failed };
    enum class Logout { pending, saved, failed };
    enum class Checkpoint { idle, deferred, pending, saved, failed };
    static constexpr auto checkpoint_interval = std::chrono::seconds(30);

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
        acknowledged_ = owned.position;
        durable_ = owned.position;
        checkpoint_due_ = std::chrono::steady_clock::now() + checkpoint_interval;
        return Poll::ready;
    }

    // Entry still owns the map lease, so a previous session's pending
    // writer cannot commit after this fresh roster read. A stale initial
    // roster must never authorize the visible spawn or a later checkpoint.
    [[nodiscard]] bool confirms_roster(const Character& current) const {
        return spawn_ && lease_ && !logout_started_ && !accepted_moves_ &&
               current.id == row_.id && current.account_id == row_.account_id &&
               current.realm_id == row_.realm_id && current.map == row_.map &&
               current.zone == row_.zone && current.flags == row_.flags &&
               current.name == row_.name && current.race == row_.race &&
               current.class_ == row_.class_ && current.gender == row_.gender &&
               current.level == row_.level &&
               map::SpawnPosition{current.position.x, current.position.y,
                                  current.position.z, current.orientation} == acknowledged_ &&
               map::SpawnPosition{row_.position.x, row_.position.y,
                                  row_.position.z, row_.orientation} == acknowledged_;
    }

    // Movement belongs only to the admitted character/map for this session.
    // Keep at most one in-flight request and one latest absolute position;
    // the next map tick acknowledges it without blocking the realm worker.
    [[nodiscard]] bool queue_position(map::SpawnPosition position) {
        if(!spawn_ || !lease_ || logout_started_ ||
           !std::isfinite(position.x) || !std::isfinite(position.y) ||
           !std::isfinite(position.z) || !std::isfinite(position.orientation)) {
            return false;
        }
        queued_ = position;
        return true;
    }

    [[nodiscard]] Motion poll_movement() {
        if(disconnect_started_ || !spawn_ || !lease_) {
            return Motion::failed;
        }
        if(movement_.valid()) {
            if(movement_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                if(std::chrono::steady_clock::now() >= movement_deadline_) {
                    lease_.reset();
                    queued_.reset();
                    return Motion::failed;
                }
                return Motion::pending;
            }
            const auto reply = movement_.get();
            if(reply.status != map::PlayerHandoff::Result::moved || !reply.movement ||
               reply.movement->map_id != static_cast<std::int32_t>(row_.map)) {
                lease_.reset();
                queued_.reset();
                return Motion::failed;
            }
            acknowledged_ = reply.movement->position;
            ++accepted_moves_;
        }
        if(queued_) {
            movement_ = mailbox_->move_scoped(static_cast<std::int32_t>(row_.map), row_.id, *queued_, lease_);
            queued_.reset();
            movement_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            return Motion::pending;
        }
        return Motion::idle;
    }

    // Periodic, bounded, dirty-only writes. Each successful acknowledgment
    // advances the compare-and-set baseline; movement may continue while
    // the writer owns its snapshot. Never issue two writes for one owner.
    [[nodiscard]] Checkpoint poll_checkpoint(const std::shared_ptr<map::LocalPositionWriter>& writer,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
        if(!spawn_ || !lease_ || logout_started_ || checkpoint_failed_) {
            return Checkpoint::failed;
        }
        if(periodic_save_.valid()) {
            return finish_periodic();
        }
        if(durable_ == acknowledged_) {
            return Checkpoint::idle;
        }
        if(now < checkpoint_due_) {
            return Checkpoint::deferred;
        }
        const auto checkpoint = position_checkpoint();
        if(!writer || !checkpoint.valid()) {
            checkpoint_failed_ = true;
            return Checkpoint::failed;
        }
        periodic_target_ = acknowledged_;
        checkpoint_due_ = now + checkpoint_interval;
        periodic_save_ = writer->submit(checkpoint, lease_);
        return Checkpoint::pending;
    }

    [[nodiscard]] bool checkpoint_pending_or_dirty() const {
        return !checkpoint_failed_ && (periodic_save_.valid() || durable_ != acknowledged_);
    }

    // Freeze new movement on explicit logout. Drain already-queued map
    // requests, then persist only the position the map actually accepted.
    // Retain the owner until the database writer acknowledges the commit.
    void begin_logout() { logout_started_ = true; }

    [[nodiscard]] Logout poll_logout(const std::shared_ptr<map::LocalPositionWriter>& writer) {
        if(!logout_started_ || disconnect_started_ || !spawn_ || !lease_ || logout_failed_ || checkpoint_failed_) {
            return Logout::failed;
        }
        if(logout_done_) {
            return Logout::saved;
        }
        if(save_.valid()) {
            if(save_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                return Logout::pending;
            }
            if(save_.get() != map::LocalPositionWriter::Result::saved) {
                logout_failed_ = true;
                return Logout::failed;
            }
            logout_done_ = true;
            return Logout::saved;
        }
        if(periodic_save_.valid()) {
            const auto result = finish_periodic();
            if(result == Checkpoint::pending) { return Logout::pending; }
            if(result == Checkpoint::failed) { return Logout::failed; }
        }
        const auto motion = poll_movement();
        if(motion == Motion::pending) {
            return Logout::pending;
        }
        if(motion == Motion::failed) {
            logout_failed_ = true;
            return Logout::failed;
        }
        const auto checkpoint = position_checkpoint();
        if(!checkpoint.valid()) {
            logout_failed_ = true;
            return Logout::failed;
        }
        if(checkpoint.before == checkpoint.after) {
            logout_done_ = true;
            return Logout::saved;
        }
        if(!writer) {
            logout_failed_ = true;
            return Logout::failed;
        }
        save_ = writer->submit(checkpoint, lease_);
        return Logout::pending;
    }

    // A transport/session exit cannot wait for another map tick or database
    // response on the realm executor. Save only the last acknowledgment
    // already observed by this owner, not queued or in-flight coordinates.
    // An explicit logout write already submitted keeps its own lease and
    // must never be submitted again. This is best effort, not crash recovery.
    [[nodiscard]] std::future<map::LocalPositionWriter::Result> checkpoint_on_disconnect(
        const std::shared_ptr<map::LocalPositionWriter>& writer) {
        if(disconnect_started_) {
            return {};
        }
        disconnect_started_ = true;
        logout_started_ = true;
        queued_.reset();
        if(!spawn_ || !lease_ || logout_done_ || logout_failed_ || checkpoint_failed_ || save_.valid() || !writer) {
            return {};
        }
        // If the periodic write is still in flight it retains the lease.
        // Never enqueue a second CAS using an unconfirmed baseline.
        if(periodic_save_.valid() && finish_periodic() != Checkpoint::saved) {
            return {};
        }
        const auto checkpoint = position_checkpoint();
        if(!checkpoint.valid() || checkpoint.before == checkpoint.after) {
            return {};
        }
        return writer->submit(checkpoint, lease_);
    }

    std::uint64_t accepted_moves() const { return accepted_moves_; }
    map::SpawnPosition acknowledged_position() const { return acknowledged_; }

    const protocol::server::PlayerSpawn& spawn() const { return spawn_.value(); }
    const Character& character() const { return row_; }
    bool bound_to(const std::shared_ptr<map::PlayerHandoff>& mailbox) const {
        return mailbox_ == mailbox;
    }

private:
    Checkpoint finish_periodic() {
        if(periodic_save_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return Checkpoint::pending;
        }
        if(periodic_save_.get() != map::LocalPositionWriter::Result::saved) {
            checkpoint_failed_ = true;
            return Checkpoint::failed;
        }
        durable_ = periodic_target_;
        return Checkpoint::saved;
    }

    dal::PositionCheckpoint position_checkpoint() const {
        return {row_.id, row_.account_id, row_.realm_id, row_.map,
                {durable_.x, durable_.y, durable_.z, durable_.orientation},
                {acknowledged_.x, acknowledged_.y, acknowledged_.z, acknowledged_.orientation}};
    }

    std::shared_ptr<map::PlayerHandoff> mailbox_;
    Character row_;
    std::shared_ptr<const map::PlayerLease> lease_;
    std::future<map::PlayerHandoff::Reply> entry_;
    std::optional<protocol::server::PlayerSpawn> spawn_;
    std::optional<map::SpawnPosition> queued_;
    std::future<map::PlayerHandoff::Reply> movement_;
    std::chrono::steady_clock::time_point movement_deadline_{};
    map::SpawnPosition acknowledged_{};
    map::SpawnPosition durable_{};
    map::SpawnPosition periodic_target_{};
    std::chrono::steady_clock::time_point checkpoint_due_{};
    std::future<map::LocalPositionWriter::Result> periodic_save_;
    bool checkpoint_failed_ = false;
    std::uint64_t accepted_moves_ = 0;
    bool disconnect_started_ = false;
    bool logout_started_ = false;
    bool logout_done_ = false;
    bool logout_failed_ = false;
    std::future<map::LocalPositionWriter::Result> save_;
};

} // world_enter, realm, ember
