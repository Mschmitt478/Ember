// SPDX-License-Identifier: MPL-2.0
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <optional>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ember::map {

// Process-local, synthetic world entities. These are not client GUIDs,
// extracted world content, or a packet layout. The map owner alone mutates
// this registry; no entity is owned by the player observing it.
struct EntityPosition {
    float x{}, y{}, z{};
    bool operator==(const EntityPosition&) const = default;
};

enum class EntityKind { object, actor };

struct WorldEntity {
    std::uint64_t id{};
    std::int32_t map_id{};
    EntityPosition position{};
    EntityKind kind{EntityKind::object};
    bool operator==(const WorldEntity&) const = default;
};

struct EntityHandle {
    std::uint64_t id{}, generation{};
    bool operator==(const EntityHandle&) const = default;
};

struct EntitySnapshot {
    WorldEntity definition;
    EntityHandle handle;
    bool active = false;
    bool operator==(const EntitySnapshot&) const = default;
};

struct EntityObservation {
    std::vector<EntitySnapshot> entities;
    bool truncated = false;
};

class MapEntityState {
public:
    enum class Placement { placed, unknown_map, invalid, duplicate, full };
    enum class Activation { activated, already_active, missing, stale, wrong_map, too_far, not_interactable };
    struct ActivationReply {
        Activation status;
        std::optional<EntitySnapshot> entity = std::nullopt;
    };
    static constexpr std::size_t max_entities = 128;
    static constexpr std::size_t max_observed = 16;
    static constexpr float max_radius = 64.f;
    static constexpr float interaction_radius = 4.f;

    explicit MapEntityState(std::span<const std::int32_t> maps)
        : maps_(maps.begin(), maps.end()) {}

    [[nodiscard]] Placement place(const WorldEntity& entity) {
        if(!maps_.contains(entity.map_id)) { return Placement::unknown_map; }
        if(!entity.id || !finite(entity.position) ||
           (entity.kind != EntityKind::object && entity.kind != EntityKind::actor)) {
            return Placement::invalid;
        }
        if(entities_.contains(entity.id)) { return Placement::duplicate; }
        if(entities_.size() >= max_entities || generation_ == std::numeric_limits<std::uint64_t>::max()) {
            return Placement::full;
        }
        entities_.emplace(entity.id, EntitySnapshot{entity,{entity.id,++generation_},false});
        return Placement::placed;
    }

    [[nodiscard]] bool retire(std::uint64_t id) { return entities_.erase(id) == 1; }

    // Synthetic one-shot activation, not a game protocol or action script.
    // An observed handle identifies one lifetime, even if an ID is later
    // reused. The map checks ownership, range, type and state before mutation.
    [[nodiscard]] ActivationReply activate(std::int32_t map_id, EntityPosition origin, EntityHandle target) {
        const auto it = entities_.find(target.id);
        if(it == entities_.end()) { return {Activation::missing}; }
        auto& snapshot = it->second;
        if(snapshot.handle != target) { return {Activation::stale}; }
        const auto& entity = snapshot.definition;
        if(entity.map_id != map_id) { return {Activation::wrong_map}; }
        if(!finite(origin) || distance_squared(entity.position,origin) > interaction_radius * interaction_radius) {
            return {Activation::too_far};
        }
        if(entity.kind != EntityKind::object) { return {Activation::not_interactable}; }
        if(snapshot.active) { return {Activation::already_active,snapshot}; }
        snapshot.active = true;
        return {Activation::activated,snapshot};
    }

    [[nodiscard]] static bool valid_radius(float radius) {
        return std::isfinite(radius) && radius > 0.f && radius <= max_radius;
    }

    // Stable nearest-first ordering, then entity ID; no hash iteration
    // order or movement packet supplies the observer's position. Distance
    // uses double precision to avoid overflowing finite float coordinates.
    [[nodiscard]] EntityObservation nearby(std::int32_t map_id, EntityPosition origin, float radius) const {
        if(!maps_.contains(map_id) || !finite(origin) || !valid_radius(radius)) { return {}; }
        struct Candidate { EntitySnapshot snapshot; double distance_squared; };
        std::vector<Candidate> candidates;
        const double limit = static_cast<double>(radius) * radius;
        for(const auto& [id, snapshot] : entities_) {
            const auto& entity = snapshot.definition;
            if(entity.map_id != map_id) { continue; }
            const double distance = distance_squared(entity.position,origin);
            if(distance <= limit) { candidates.push_back({snapshot, distance}); }
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            return a.distance_squared == b.distance_squared ? a.snapshot.definition.id < b.snapshot.definition.id : a.distance_squared < b.distance_squared;
        });
        EntityObservation observation;
        observation.truncated = candidates.size() > max_observed;
        const auto count = std::min(candidates.size(), max_observed);
        observation.entities.reserve(count);
        for(std::size_t i = 0; i < count; ++i) { observation.entities.push_back(candidates[i].snapshot); }
        return observation;
    }

private:
    static double distance_squared(EntityPosition a, EntityPosition b) {
        const double dx = static_cast<double>(a.x) - b.x;
        const double dy = static_cast<double>(a.y) - b.y;
        const double dz = static_cast<double>(a.z) - b.z;
        return dx*dx + dy*dy + dz*dz;
    }

    static bool finite(EntityPosition p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
    }

    std::unordered_set<std::int32_t> maps_;
    std::unordered_map<std::uint64_t, EntitySnapshot> entities_;
    std::uint64_t generation_ = 0;
};

} // map, ember
