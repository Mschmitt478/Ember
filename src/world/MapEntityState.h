// SPDX-License-Identifier: MPL-2.0
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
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

struct EntityObservation {
    std::vector<WorldEntity> entities;
    bool truncated = false;
};

class MapEntityState {
public:
    enum class Placement { placed, unknown_map, invalid, duplicate, full };
    static constexpr std::size_t max_entities = 128;
    static constexpr std::size_t max_observed = 16;
    static constexpr float max_radius = 64.f;

    explicit MapEntityState(std::span<const std::int32_t> maps)
        : maps_(maps.begin(), maps.end()) {}

    [[nodiscard]] Placement place(const WorldEntity& entity) {
        if(!maps_.contains(entity.map_id)) { return Placement::unknown_map; }
        if(!entity.id || !finite(entity.position) ||
           (entity.kind != EntityKind::object && entity.kind != EntityKind::actor)) {
            return Placement::invalid;
        }
        if(entities_.contains(entity.id)) { return Placement::duplicate; }
        if(entities_.size() >= max_entities) { return Placement::full; }
        entities_.emplace(entity.id, entity);
        return Placement::placed;
    }

    [[nodiscard]] bool retire(std::uint64_t id) { return entities_.erase(id) == 1; }

    [[nodiscard]] static bool valid_radius(float radius) {
        return std::isfinite(radius) && radius > 0.f && radius <= max_radius;
    }

    // Stable nearest-first ordering, then entity ID; no hash iteration
    // order or movement packet supplies the observer's position. Distance
    // uses double precision to avoid overflowing finite float coordinates.
    [[nodiscard]] EntityObservation nearby(std::int32_t map_id, EntityPosition origin, float radius) const {
        if(!maps_.contains(map_id) || !finite(origin) || !valid_radius(radius)) { return {}; }
        struct Candidate { WorldEntity entity; double distance_squared; };
        std::vector<Candidate> candidates;
        const double limit = static_cast<double>(radius) * radius;
        for(const auto& [id, entity] : entities_) {
            if(entity.map_id != map_id) { continue; }
            const double dx = static_cast<double>(entity.position.x) - origin.x;
            const double dy = static_cast<double>(entity.position.y) - origin.y;
            const double dz = static_cast<double>(entity.position.z) - origin.z;
            const double distance = dx*dx + dy*dy + dz*dz;
            if(distance <= limit) { candidates.push_back({entity, distance}); }
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            return a.distance_squared == b.distance_squared ? a.entity.id < b.entity.id : a.distance_squared < b.distance_squared;
        });
        EntityObservation observation;
        observation.truncated = candidates.size() > max_observed;
        const auto count = std::min(candidates.size(), max_observed);
        observation.entities.reserve(count);
        for(std::size_t i = 0; i < count; ++i) { observation.entities.push_back(candidates[i].entity); }
        return observation;
    }

private:
    static bool finite(EntityPosition p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
    }

    std::unordered_set<std::int32_t> maps_;
    std::unordered_map<std::uint64_t, WorldEntity> entities_;
};

} // map, ember
