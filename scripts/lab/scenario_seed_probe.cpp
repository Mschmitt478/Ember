// SPDX-License-Identifier: MPL-2.0
#include <world/ScenarioSeed.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string_view>

namespace {
using namespace ember::map;
using Error = ScenarioSeed::Error;
constexpr std::array maps{4242,4244};

void require(bool ok, std::string_view message) {
    if(!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(EXIT_FAILURE); }
}

ScenarioSeed parse(const std::string& text) {
    std::istringstream input(text);
    return parse_scenario_seed(input,maps);
}

void reject(const std::string& text, Error expected) {
    const auto result = parse(text);
    require(!result.valid() && result.error == expected && result.entities.empty() && !result.objective,
            "invalid document yields no partial entities");
}
}

int main() {
    const auto valid = parse("# comment\r\n\r\nember-scenario 1\r\nactor 1 4242 1.5 -2 3\r\nobject 2 4244 4 5 6");
    require(valid.valid() && valid.entities == std::vector{
        WorldEntity{1,4242,{1.5f,-2,3},EntityKind::actor},WorldEntity{2,4244,{4,5,6},EntityKind::object}},
        "version one parses original static positions and kinds");
    require(parse("ember-scenario 1\n").valid(),"an explicitly empty scenario is valid");
    reject("",Error::header);
    reject("ember-scenario 2\nactor 1 4242 0 0 0",Error::header);
    const std::string prefix = "ember-scenario 1\nactor 1 4242 0 0 0\n";
    reject(prefix+"object 1 4244 1 2 3",Error::invalid_entity);
    reject(prefix+"object 2 4243 1 2 3",Error::invalid_entity);
    reject(prefix+"object 0 4242 1 2 3",Error::invalid_entity);
    reject(prefix+"object 2 4242 nan 2 3",Error::invalid_entity);
    reject(prefix+"object 2 4242 inf 2 3",Error::invalid_entity);
    reject(prefix+"object -1 4242 1 2 3",Error::record);
    reject(prefix+"object 2x 4242 1 2 3",Error::record);
    reject(prefix+"object 2 4242 1e200 2 3",Error::record);
    reject(prefix+"object 2 4242 1 2 3 extra",Error::record);
    reject(prefix+"object 2 4242 1 2",Error::record);
    reject(prefix+"include /tmp/other",Error::record);
    reject(prefix+std::string("a\0b",3),Error::record);
    reject(std::string(scenario_byte_limit+1,' '),Error::size_limit);
    std::string capped = "ember-scenario 1\n";
    for(std::size_t i=1; i<=MapEntityState::max_entities; ++i) {
        capped += "object "+std::to_string(i)+" 4242 0 0 0\n";
    }
    require(parse(capped).entities.size()==MapEntityState::max_entities,"exact capacity allowed");
    reject(capped+"actor 1000 4242 0 0 0\n",Error::invalid_entity);
    const std::string goal_seed = "ember-scenario 1\nobject 10 4242 0 0 0\nobject 11 4242 0 0 1\nactor 12 4242 0 1 0\nobject 13 4244 0 0 0\n";
    const auto valid_goal = parse(goal_seed+"objective 42 10 11\n");
    require(valid_goal.valid() && valid_goal.objective == ObjectiveDefinition{42,{10,11}}, "ordered objective parses");
    reject(goal_seed+"objective 42 10",Error::invalid_objective);
    reject(goal_seed+"objective 42 10 10",Error::invalid_objective);
    reject(goal_seed+"objective 42 10 12",Error::invalid_objective);
    reject(goal_seed+"objective 42 10 13",Error::invalid_objective);
    reject(goal_seed+"objective 42 10 99",Error::invalid_objective);
    reject(goal_seed+"objective 0 10 11",Error::invalid_objective);
    reject(goal_seed+"objective 42 10 11\nobjective 43 11 10",Error::invalid_objective);
    reject(goal_seed+"objective 42 10 11\nobject 15 4242 1 1 1",Error::record);
    std::cout << "PASS: ordered scenario definition rejects missing, duplicate, cross-map or non-object steps atomically.\n";
    std::cout << "PASS: scenario v1 validates all records atomically; strict values, maps, duplicates, limits and unknown directives refused. No client.\n";
}
