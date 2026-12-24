/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#include <world/LocalWorldBridge.h>
#include <world/Service.h>
#include <commands/Commands.h>
#include <logger/Logger.h>
#include <boost/program_options.hpp>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace std::chrono_literals;
using namespace ember::map;
using Result = PlayerHandoff::Result;

std::vector<WorldEntity> definitions(const EntityObservation& observation) {
    std::vector<WorldEntity> result;
    for(const auto& entity : observation.entities) { result.push_back(entity.definition); }
    return result;
}

bool expect(std::future<PlayerHandoff::Reply> future, Result expected) {
    return future.wait_for(2s) == std::future_status::ready && future.get().status == expected;
}

bool exercise(ember::world::Service& world, const boost::program_options::variables_map& args) {
    auto bridge = std::make_shared<LocalWorldBridge>();
    ember::Service& service = world;
    service.set_local_world_bridge(bridge);
    if(bridge->acquire()) {
        return false;
    }
    std::promise<int> completion;
    auto result = completion.get_future();
    std::jthread runner([&](std::stop_token stop) {
        std::stop_callback on_stop(stop, [&] { service.stop(); });
        try {
            completion.set_value(service.run(args));
        } catch(...) {
            completion.set_exception(std::current_exception());
        }
    });

    std::shared_ptr<PlayerHandoff> mailbox;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while(!(mailbox = bridge->acquire())) {
        if(std::chrono::steady_clock::now() >= deadline ||
           result.wait_for(0s) == std::future_status::ready) {
            return false;
        }
        std::this_thread::sleep_for(10ms);
    }
    constexpr SpawnPosition start{12.5f,-34.25f,56.75f,1.25f};
    constexpr SpawnPosition end{15.5f,-30.25f,56.75f,2.0f};
    if(!expect(mailbox->enter(4242, 9201, start), Result::attached) ||
       !expect(mailbox->enter(4242, 9201, {}), Result::already_owned) ||
       !expect(mailbox->enter(4243, 9202, start), Result::unknown_map) ||
       !expect(mailbox->move(4242, 9201, end), Result::moved)) {
        return false;
    }
    auto leave = mailbox->leave(9201);
    if(leave.wait_for(2s) != std::future_status::ready) {
        return false;
    }
    auto detached = leave.get();
    if(detached.status != Result::detached || !detached.departure ||
       detached.departure->map_id != 4242 || detached.departure->position != end ||
       detached.departure->updates == 0 ||
       !expect(mailbox->move(4242, 9201, start), Result::not_owned)) {
        return false;
    }
    std::cout << "World service-owned character 9201 moved to ("
              << detached.departure->position.x << ", " << detached.departure->position.y
              << ", " << detached.departure->position.z << ") and departed.\n";
    auto session = std::make_shared<const PlayerLease>();
    const std::weak_ptr<const PlayerLease> stale = session;
    auto other = std::make_shared<const PlayerLease>();
    auto enter = mailbox->enter_scoped(4242, 9201, start, session);
    if(enter.wait_for(2s) != std::future_status::ready) {
        return false;
    }
    const auto arrived = enter.get();
    if(arrived.status != Result::attached || !arrived.arrival ||
       arrived.arrival->position != start || arrived.arrival->map_id != 4242 ||
       !expect(mailbox->enter_scoped(4242, 9201, end, other), Result::already_owned) ||
       !expect(mailbox->move_scoped(4242, 9201, end, other), Result::not_owned) ||
       !expect(mailbox->move_scoped(4242, 9201, end, session), Result::moved)) {
        return false;
    }
    // The loaded scene contains two objects and an actor, plus an ordered
    // two-step synthetic objective. Demonstrate that the service, not the
    // test harness, decides whether an activation progresses the objective.
    const WorldEntity seeded_object{8100,4242,{start.x,start.y,start.z},EntityKind::object};
    const WorldEntity seeded_actor{8101,4242,{start.x,start.y,start.z+1},EntityKind::actor};
    const WorldEntity seeded_second{8102,4242,{end.x,end.y,end.z},EntityKind::object};
    auto view_goal = [&]() -> std::optional<EntityObservation> {
        auto future = mailbox->observe_entities(9201,8,session);
        if(future.wait_for(2s) != std::future_status::ready) { return std::nullopt; }
        auto reply = future.get();
        if(reply.status != Result::observed) { return std::nullopt; }
        return std::move(reply.observation);
    };
    const auto seed_view = view_goal();
    if(!seed_view || definitions(*seed_view) != std::vector{seeded_second,seeded_object,seeded_actor} ||
       !seed_view->objective || *seed_view->objective != ObjectiveProgress{42,4242,0,2,false}) { return false; }
    std::cout << "PASS: real World Service loaded three declarative synthetic seed entities and ordered objective before publication. No client.\n";
    const auto view_delta = [&](const std::shared_ptr<const PlayerLease>& scope, float radius, bool reset = false) -> std::optional<EntityViewDelta> {
        auto future = mailbox->observe_entity_delta(9201,radius,scope,reset);
        if(future.wait_for(2s) != std::future_status::ready) { return std::nullopt; }
        auto reply = future.get();
        return reply.status == Result::entity_delta ? std::move(reply.delta) : std::nullopt;
    };
    const auto initial_delta = view_delta(session,8);
    const auto unchanged_delta = view_delta(session,8);
    if(!initial_delta || !initial_delta->reset || initial_delta->upserts.size()!=3 ||
       !unchanged_delta || unchanged_delta->reset || !unchanged_delta->upserts.empty() || !unchanged_delta->removed.empty() ||
       !expect(mailbox->observe_entity_delta(9201,8,other),Result::not_owned)) { return false; }
    const auto last_handle = seed_view->entities[0].handle;
    const auto first_handle = seed_view->entities[1].handle;
    if(!expect(mailbox->activate_entity(9201,last_handle,session),Result::entity_prerequisite) ||
       !expect(mailbox->move_scoped(4242,9201,start,session),Result::moved) ||
       !expect(mailbox->activate_entity(9201,first_handle,session),Result::entity_activated)) { return false; }
    const auto partial_delta = view_delta(session,8);
    if(!partial_delta || partial_delta->reset || partial_delta->upserts.size()!=1 ||
       partial_delta->upserts[0].handle!=first_handle || !partial_delta->upserts[0].active ||
       partial_delta->objective != ObjectiveProgress{42,4242,1,2,false}) { return false; }
    const auto partial = view_goal();
    if(!partial || !partial->objective || *partial->objective != ObjectiveProgress{42,4242,1,2,false} ||
       !expect(mailbox->move_scoped(4242,9201,end,session),Result::moved) ||
       !expect(mailbox->activate_entity(9201,last_handle,session),Result::entity_activated) ||
       !expect(mailbox->activate_entity(9201,last_handle,session),Result::entity_already_active)) { return false; }
    const auto finished_delta = view_delta(session,8);
    if(!finished_delta || finished_delta->reset || finished_delta->upserts.size()!=1 ||
       finished_delta->upserts[0].handle!=last_handle || !finished_delta->upserts[0].active ||
       finished_delta->objective != ObjectiveProgress{42,4242,2,2,false}) { return false; }
    const auto completed = view_goal();
    if(!completed || !completed->objective || !completed->objective->complete() ||
       *completed->objective != ObjectiveProgress{42,4242,2,2,false} ||
       !expect(mailbox->retire_entity(seeded_object.id),Result::entity_retired) ||
       !expect(mailbox->retire_entity(seeded_actor.id),Result::entity_retired) ||
       !expect(mailbox->retire_entity(seeded_second.id),Result::entity_retired)) { return false; }
    const auto retired_delta = view_delta(session,8);
    if(!retired_delta || retired_delta->reset || retired_delta->removed.size()!=3 ||
       !retired_delta->order.empty() || !retired_delta->upserts.empty()) { return false; }
    std::cout << "PASS: real World Service projected initial view, no-op, activation updates, objective progress and view removal. No client.\n";
    std::cout << "PASS: ordered scenario replay rejected premature activation, progressed 0/2 -> 1/2 -> 2/2, and duplicate did not advance. No client.\n";
    const WorldEntity marker{8001,4242,{end.x,end.y,end.z},EntityKind::object};
    const WorldEntity actor{8002,4242,{end.x+1,end.y,end.z},EntityKind::actor};
    const WorldEntity far{8003,4242,{end.x+30,end.y,end.z},EntityKind::object};
    if(!expect(mailbox->place_entity(marker), Result::entity_placed) ||
       !expect(mailbox->place_entity(actor), Result::entity_placed) ||
       !expect(mailbox->place_entity(far), Result::entity_placed) ||
       !expect(mailbox->observe_entities(9201,5,other), Result::not_owned)) { return false; }
    auto observed = mailbox->observe_entities(9201,5,session);
    if(observed.wait_for(2s) != std::future_status::ready) { return false; }
    auto near = observed.get();
    if(near.status != Result::observed || !near.observation ||
       definitions(*near.observation) != std::vector{marker,actor} || near.observation->truncated) { return false; }
    const auto marker_handle = near.observation->entities[0].handle;
    const auto actor_handle = near.observation->entities[1].handle;
    if(!expect(mailbox->activate_entity(9201,marker_handle,other),Result::not_owned) ||
       !expect(mailbox->activate_entity(9201,actor_handle,session),Result::entity_not_interactable)) { return false; }
    auto activated = mailbox->activate_entity(9201,marker_handle,session);
    if(activated.wait_for(2s) != std::future_status::ready) { return false; }
    const auto action = activated.get();
    if(action.status != Result::entity_activated || !action.activated || !action.activated->active ||
       !expect(mailbox->activate_entity(9201,marker_handle,session),Result::entity_already_active)) { return false; }
    auto wider = mailbox->observe_entities(9201,32,session);
    if(wider.wait_for(2s) != std::future_status::ready) { return false; }
    const auto all = wider.get();
    if(all.status != Result::observed || !all.observation || all.observation->entities.size() != 3 ||
       !expect(mailbox->activate_entity(9201,all.observation->entities.back().handle,session),Result::entity_too_far)) { return false; }
    session.reset();
    if(!stale.expired() ||
       !expect(mailbox->enter_scoped(4242, 9201, end, other), Result::attached) ||
       !expect(mailbox->leave_scoped(9201, stale), Result::not_owned) ||
       !expect(mailbox->observe_entities(9201,5,stale), Result::not_owned) ||
       !expect(mailbox->activate_entity(9201,marker_handle,stale),Result::not_owned)) {
        return false;
    }
    const auto replacement_delta = view_delta(other,8);
    if(!replacement_delta || !replacement_delta->reset || replacement_delta->removed.size()!=0 ||
       replacement_delta->upserts.size()!=2) { return false; }
    auto next_owner = mailbox->observe_entities(9201,5,other);
    if(next_owner.wait_for(2s) != std::future_status::ready) { return false; }
    const auto next_view = next_owner.get();
    if(next_view.status != Result::observed || !next_view.observation || next_view.observation->entities.size() != 2 ||
       !next_view.observation->entities[0].active || !next_view.observation->objective ||
       !next_view.observation->objective->complete() || !expect(mailbox->retire_entity(marker.id),Result::entity_retired) ||
       !expect(mailbox->activate_entity(9201,marker_handle,other),Result::entity_missing)) { return false; }
    std::cout << "PASS: real World Service activated a nearby object once, rejected invalid interactions, and retained state across owner replacement. No client.\n";
    auto retained = mailbox->observe_entities(9201,5,other);
    if(retained.wait_for(2s) != std::future_status::ready) { return false; }
    auto remaining = retained.get();
    if(remaining.status != Result::observed || !remaining.observation ||
       definitions(*remaining.observation) != std::vector{actor} ||
       !expect(mailbox->move_scoped(4242,9201,{far.position.x,far.position.y,far.position.z,0},other), Result::moved)) {
        return false;
    }
    auto after_move = mailbox->observe_entities(9201,5,other);
    if(after_move.wait_for(2s) != std::future_status::ready) { return false; }
    const auto moved_view = after_move.get();
    if(moved_view.status != Result::observed || !moved_view.observation ||
       definitions(*moved_view.observation) != std::vector{far} ||
       !expect(mailbox->leave_scoped(9201,other), Result::detached)) { return false; }
    std::cout << "PASS: real World Service independently owns synthetic entities; scoped proximity changed with player movement and retirement. No client.\n";
    std::cout << "PASS: real map loop reclaimed disconnected session; duplicate and stale callers refused.\n";
    runner.request_stop();
    runner.join();
    if(result.get() != EXIT_SUCCESS || bridge->acquire() ||
       !expect(mailbox->enter(4242, 9201, start), Result::stopped)) {
        return false;
    }
    std::cout << "PASS: real World Service accepted process-local work and withdrew its mailbox on stop. No client login.\n";
    return true;
}
}

int main(int argc, char** argv) try {
    if(argc != 2 && argc != 3) {
        std::cerr << "Usage: ember-lab-local-world <disposable world config>\n";
        return EXIT_FAILURE;
    }
    boost::program_options::variables_map args;
    std::ifstream file(argv[1]);
    if(!file) {
        return EXIT_FAILURE;
    }
    boost::program_options::store(boost::program_options::parse_config_file(file, ember::world::Service::options(), true), args);
    boost::program_options::notify(args);
    if(args["spark.address"].as<std::string>() != "127.0.0.1" ||
       args["world.map_id"].as<std::vector<std::int32_t>>() != std::vector<std::int32_t>{4242}) {
        return EXIT_FAILURE;
    }
    ember::log::Logger logger;
    auto registry = ember::commands::create("lab");
    ember::world::Service world(logger, *registry);
    if(argc == 3) {
        const std::string_view mode = argv[2];
        auto bridge = std::make_shared<LocalWorldBridge>();
        if(mode == "--reject-scenario" || mode == "--reject-objective") {
            world.set_local_world_bridge(bridge);
        } else if(mode != "--reject-without-opt-in") {
            return EXIT_FAILURE;
        }
        if(world.run(args) != EXIT_FAILURE || bridge->acquire()) { return EXIT_FAILURE; }
        if(mode == "--reject-scenario") {
            std::cout << "PASS: duplicate declarative seed rejected before map publication.\n";
        } else if(mode == "--reject-objective") {
            std::cout << "PASS: invalid objective rejected before map publication.\n";
        } else {
            std::cout << "PASS: scenario seed refused outside local-world opt-in.\n";
        }
        return EXIT_SUCCESS;
    }
    return exercise(world, args) ? EXIT_SUCCESS : EXIT_FAILURE;
} catch(const std::exception& e) {
    std::cerr << "Local world service smoke failed: " << e.what() << '\n';
    return EXIT_FAILURE;
}
