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
    require(nearby->entities == std::vector{object,actor} && !nearby->truncated,
            "same map, near first, stable ID ties, no distant or foreign-map entity");
    execute(mailbox.observe_entities(7,5,wrong),Result::not_owned);
    execute(mailbox.observe_entities(7,65,owner),Result::invalid_radius);
    execute(mailbox.observe_entities(7,std::numeric_limits<float>::quiet_NaN(),owner),Result::invalid_radius);
    execute(mailbox.enter(4242,8,{}),Result::attached);
    execute(mailbox.observe_entities(8,5,owner),Result::not_owned);
    execute(mailbox.move_scoped(4242,7,{30,0,0,0},owner),Result::moved);
    require(execute(mailbox.observe_entities(7,5,owner),Result::observed).observation->entities == std::vector{far},
            "observation follows map-owned movement, not a supplied origin");
    const std::weak_ptr<const PlayerLease> stale = owner;
    owner.reset();
    execute(mailbox.observe_entities(7,5,stale),Result::not_owned);
    execute(mailbox.enter_scoped(4242,7,{0,0,0,0},wrong),Result::attached);
    require(execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation->entities == std::vector{object,actor},
            "entities outlive the observing player and are visible to the next owner");
    execute(mailbox.retire_entity(object.id),Result::entity_retired);
    execute(mailbox.retire_entity(object.id),Result::entity_missing);
    require(execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation->entities == std::vector{actor},
            "retired entity no longer observed");
    for(std::uint64_t i=0;i<MapEntityState::max_entities-3;++i) {
        execute(mailbox.place_entity({2000+i,4242,{0,0,0},EntityKind::object}),Result::entity_placed);
    }
    execute(mailbox.place_entity({9999,4242,{0,0,0},EntityKind::object}),Result::entity_full);
    const auto bounded = execute(mailbox.observe_entities(7,5,wrong),Result::observed).observation;
    require(bounded->truncated && bounded->entities.size()==MapEntityState::max_observed && bounded->entities.front().id==2000,
            "bounded observation preserves nearest-first order and reports truncation");
    auto canceled = mailbox.observe_entities(7,5,wrong);
    mailbox.close();
    require(canceled.get().status == Result::stopped && mailbox.place_entity(actor).get().status == Result::stopped,
            "close cancels observations and refuses placement");
    std::cout << "PASS: map-owned static entities, scoped proximity, movement, independent lifetime, retirement, stable bounds and shutdown. No client.\n";
}
