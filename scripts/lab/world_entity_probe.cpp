// SPDX-License-Identifier: MPL-2.0
#include <world/MapPlayerHandoff.h>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace {
using namespace ember::map;
using namespace std::chrono_literals;
using Result = PlayerHandoff::Result;

void require(bool ok, std::string_view message) {
    if(!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(EXIT_FAILURE); }
}
std::vector<WorldEntity> definitions(const EntityObservation& observation) {
    std::vector<WorldEntity> result;
    for(const auto& entity : observation.entities) { result.push_back(entity.definition); }
    return result;
}

}

int main() {
    constexpr std::array maps{4242,4244};
    PlayerState state(maps);
    PlayerHandoff mailbox(4);
    auto owner = std::make_shared<const PlayerLease>();
    auto wrong = std::make_shared<const PlayerLease>();
    const WorldEntity actor{1001,4242,{2,0,0},EntityKind::actor};
    const WorldEntity object{1000,4242,{-2,0,0},EntityKind::object};
    const WorldEntity far{1002,4242,{30,0,0},EntityKind::object};
    const WorldEntity elsewhere{1003,4244,{0,0,0},EntityKind::actor};
    auto execute = [&](std::future<PlayerHandoff::Reply> pending, Result expected) {
        require(pending.wait_for(0s) == std::future_status::timeout, "only map tick may complete work");
        tick_players(state,mailbox);
        require(pending.wait_for(0s) == std::future_status::ready, "map completed request");
        auto reply = pending.get();
        require(reply.status == expected, "expected result");
        require(reply.observation.has_value() == (expected == Result::observed), "observation only on success");
        require(reply.activated.has_value() == (expected == Result::entity_activated || expected == Result::entity_already_active),
                "activation snapshot only on success");
        return reply;
    };
    execute(mailbox.place_entity(actor),Result::entity_placed);
    execute(mailbox.place_entity(object),Result::entity_placed);
    execute(mailbox.place_entity(far),Result::entity_placed);
    execute(mailbox.place_entity(elsewhere),Result::entity_placed);
    execute(mailbox.place_entity(actor),Result::entity_duplicate);
    execute(mailbox.place_entity({1004,4243,{0,0,0},EntityKind::object}),Result::unknown_map);
    execute(mailbox.place_entity({0,4242,{0,0,0},EntityKind::object}),Result::entity_invalid);
    execute(mailbox.place_entity({1004,4242,{std::numeric_limits<float>::infinity(),0,0},EntityKind::object}),Result::entity_invalid);
    execute(mailbox.observe_entities(7,5,owner),Result::not_owned);
    execute(mailbox.enter_scoped(4242,7,{0,0,0,0},owner),Result::attached);
    auto nearby = execute(mailbox.observe_entities(7,5,owner),Result::observed).observation;
    require(definitions(*nearby) == std::vector{object,actor} && !nearby->truncated,
            "same map, near first, stable ID ties, no distant or foreign-map entity");
    const auto object_handle = nearby->entities[0].handle;
    const auto actor_handle = nearby->entities[1].handle;
    require(object_handle.id == object.id && object_handle.generation != 0 && !nearby->entities[0].active,
            "observed handle identifies inactive lifetime");
    execute(mailbox.activate_entity(7,object_handle,wrong),Result::not_owned);
    execute(mailbox.activate_entity(7,actor_handle,owner),Result::entity_not_interactable);
    require(execute(mailbox.activate_entity(7,object_handle,owner),Result::entity_activated).activated->active,
            "nearby owned object activates once");
    require(execute(mailbox.activate_entity(7,object_handle,owner),Result::entity_already_active).activated->active,
            "duplicate activation is idempotent");
    auto other_map_owner = std::make_shared<const PlayerLease>();
    execute(mailbox.enter_scoped(4244,9,{},other_map_owner),Result::attached);
    const auto foreign = execute(mailbox.observe_entities(9,5,other_map_owner),Result::observed).observation;
    execute(mailbox.activate_entity(7,foreign->entities[0].handle,owner),Result::wrong_map);
    execute(mailbox.observe_entities(7,5,wrong),Result::not_owned);
    execute(mailbox.observe_entities(7,65,owner),Result::invalid_radius);
    execute(mailbox.observe_entities(7,std::numeric_limits<float>::quiet_NaN(),owner),Result::invalid_radius);
    execute(mailbox.enter(4242,8,{}),Result::attached);
    execute(mailbox.observe_entities(8,5,owner),Result::not_owned);
    execute(mailbox.move_scoped(4242,7,{30,0,0,0},owner),Result::moved);
    execute(mailbox.activate_entity(7,object_handle,owner),Result::entity_too_far);
    require(definitions(*execute(mailbox.observe_entities(7,5,owner),Result::observed).observation) == std::vector{far},
            "observation follows map-owned movement, not a supplied origin");
    const std::weak_ptr<const PlayerLease> stale = owner;
    owner.reset();
    execute(mailbox.observe_entities(7,5,stale),Result::not_owned);
    execute(mailbox.activate_entity(7,object_handle,stale),Result::not_owned);
    execute(mailbox.enter_scoped(4242,7,{0,0,0,0},wrong),Result::attached);
    require(definitions(*execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation) == std::vector{object,actor},
            "entities outlive the observing player and are visible to the next owner");
    require(execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation->entities.front().active,
            "object activation survives player replacement");
    execute(mailbox.retire_entity(object.id),Result::entity_retired);
    execute(mailbox.retire_entity(object.id),Result::entity_missing);
    execute(mailbox.activate_entity(7,object_handle,wrong),Result::entity_missing);
    execute(mailbox.place_entity(object),Result::entity_placed);
    execute(mailbox.activate_entity(7,object_handle,wrong),Result::entity_stale);
    const auto replacement = execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation;
    require(replacement->entities.front().handle != object_handle && !replacement->entities.front().active,
            "reused ID starts a new inactive lifetime");
    require(execute(mailbox.activate_entity(7,replacement->entities.front().handle,wrong),Result::entity_activated).activated->active,
            "fresh handle can activate replacement");
    execute(mailbox.retire_entity(object.id),Result::entity_retired);
    require(definitions(*execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation) == std::vector{actor},
            "retired entity no longer observed");
    for(std::uint64_t i=0;i<MapEntityState::max_entities-3;++i) {
        execute(mailbox.place_entity({2000+i,4242,{0,0,0},EntityKind::object}),Result::entity_placed);
    }
    execute(mailbox.place_entity({9999,4242,{0,0,0},EntityKind::object}),Result::entity_full);
    const auto bounded = execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation;
    require(bounded->truncated && bounded->entities.size()==MapEntityState::max_observed && bounded->entities.front().definition.id==2000,
            "bounded observation preserves nearest-first order and reports truncation");
    auto canceled = mailbox.observe_entities(7,5,wrong);
    mailbox.close();
    require(canceled.get().status == Result::stopped && mailbox.place_entity(actor).get().status == Result::stopped,
            "close cancels observations and refuses placement");
    // Independent replay proves the scene state and its prerequisites are
    // deterministic. A retired unfinished step invalidates the objective.
    const auto replay = [&]() {
        PlayerState scene(maps);
        require(scene.place_entity(object) == MapEntityState::Placement::placed &&
                scene.place_entity(far) == MapEntityState::Placement::placed &&
                scene.place_entity(actor) == MapEntityState::Placement::placed, "objective fixture content");
        require(!scene.configure_objective({42,{object.id,actor.id}}), "actor cannot become an objective step");
        require(scene.configure_objective({42,{object.id,far.id}}), "ordered objective configured once");
        require(!scene.configure_objective({43,{far.id,object.id}}), "second objective refused");
        auto session = std::make_shared<const PlayerLease>();
        require(scene.attach(4242,7,{30,0,0,0},session) == PlayerState::AttachResult::attached,"objective observer enters");
        const auto start = scene.observe_entities(7,64,session);
        require(start && start->objective == ObjectiveProgress{42,4242,0,2,false},"initial goal progress");
        const auto last_handle = start->entities[0].handle;
        // Find by ID rather than relying on ordering for the first handle.
        const auto first = std::find_if(start->entities.begin(),start->entities.end(),[&](const auto& e){return e.definition.id==object.id;});
        require(first != start->entities.end(),"objective first step observed");
        require(scene.activate_entity(7,last_handle,session)->status == MapEntityState::Activation::prerequisite,"out-of-order step blocked");
        require(scene.move(4242,7,{0,0,0,0},session)==PlayerState::MoveResult::moved,"walk to first step");
        require(scene.activate_entity(7,first->handle,session)->status == MapEntityState::Activation::activated,"first step activates");
        require(scene.observe_entities(7,4,session)->objective == ObjectiveProgress{42,4242,1,2,false},"goal advances once");
        require(scene.move(4242,7,{30,0,0,0},session)==PlayerState::MoveResult::moved,"walk to second step");
        require(scene.activate_entity(7,last_handle,session)->status == MapEntityState::Activation::activated,"second step activates");
        const auto final = scene.observe_entities(7,4,session)->objective;
        require(final && final->complete() && final->completed == 2,"goal completes");
        return *final;
    };
    require(replay() == replay(),"fresh independent replays yield identical objective progress");
    {
        PlayerState scene(maps);
        require(scene.place_entity(object)==MapEntityState::Placement::placed && scene.place_entity(far)==MapEntityState::Placement::placed &&
                scene.configure_objective({43,{object.id,far.id}}),"invalidation fixture setup");
        require(scene.retire_entity(far.id),"retire unfinished objective step");
        auto session = std::make_shared<const PlayerLease>();
        require(scene.attach(4242,7,{},session)==PlayerState::AttachResult::attached,"invalidation observer enters");
        const auto view = scene.observe_entities(7,5,session);
        require(view && view->objective && view->objective->invalidated && !view->objective->complete(),"objective invalidated, never falsely completes");
        require(scene.activate_entity(7,view->entities[0].handle,session)->status == MapEntityState::Activation::prerequisite,"invalidated objective cannot advance");
    }
    std::cout << "PASS: independent objective replays complete identically; retirement invalidates unfinished goal. No client.\n";
    std::cout << "PASS: bounded one-shot interaction rejects wrong scope, map, type, range and stale lifetime; repeat is idempotent. No client.\n";
    std::cout << "PASS: map-owned static entities, scoped proximity, movement, independent lifetime, retirement, stable bounds and shutdown. No client.\n";
}
