// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "MapEntityState.h"
#include <charconv>
#include <istream>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace ember::map {

// Versioned, asset-free static scenario input. A complete validation pass
// precedes publication of any entity or world service. No imports, includes,
// network references, commands, or client data are part of this format.
struct ScenarioSeed {
    enum class Error { none, input, size_limit, header, record, invalid_entity, invalid_objective };
    std::vector<WorldEntity> entities;
    Error error = Error::none;
    std::size_t line = 0;
    std::optional<ObjectiveDefinition> objective = std::nullopt;
    [[nodiscard]] bool valid() const { return error == Error::none; }
};

inline constexpr std::size_t scenario_byte_limit = 16384;

namespace scenario_detail {
template<typename T>
bool number(std::string_view text, T& value) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
}

inline ScenarioSeed parse_scenario_seed(std::istream& input, std::span<const std::int32_t> maps) {
    using Error = ScenarioSeed::Error;
    std::string bytes(scenario_byte_limit + 1, '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const auto count = static_cast<std::size_t>(input.gcount());
    if(count > scenario_byte_limit) { return {{}, Error::size_limit, 0}; }
    if(input.bad() || (input.fail() && !input.eof())) { return {{}, Error::input, 0}; }
    bytes.resize(count);
    if(bytes.find('\0') != std::string::npos) { return {{}, Error::record, 0}; }
    std::istringstream source(std::move(bytes));
    source.imbue(std::locale::classic());
    MapEntityState validation(maps);
    ScenarioSeed result;
    bool header = false;
    for(std::string line; std::getline(source, line);) {
        ++result.line;
        auto fail = [&](Error error) { return ScenarioSeed{{},error,result.line}; };
        std::istringstream record(std::move(line));
        record.imbue(std::locale::classic());
        std::vector<std::string> fields;
        for(std::string field; record >> field;) {
            if(fields.empty() && field.front() == '#') { break; }
            fields.push_back(std::move(field));
            if(fields.size() > MapEntityState::max_objective_steps + 2) { return fail(Error::record); }
        }
        if(fields.empty()) { continue; }
        if(!header) {
            if(fields.size() != 2 || fields[0] != "ember-scenario" || fields[1] != "1") {
                return fail(Error::header);
            }
            header = true;
            continue;
        }
        if(fields[0] == "objective") {
            if(result.objective || fields.size() < 4) { return fail(Error::invalid_objective); }
            ObjectiveDefinition objective;
            if(!scenario_detail::number(fields[1],objective.id)) { return fail(Error::invalid_objective); }
            for(std::size_t i=2; i<fields.size(); ++i) {
                std::uint64_t id{};
                if(!scenario_detail::number(fields[i],id)) { return fail(Error::invalid_objective); }
                objective.steps.push_back(id);
            }
            if(!validation.configure_objective(objective)) { return fail(Error::invalid_objective); }
            result.objective = std::move(objective);
            continue;
        }
        if(result.objective) { return fail(Error::record); }
        if(fields.size() != 6 || (fields[0] != "object" && fields[0] != "actor")) {
            return fail(Error::record);
        }
        WorldEntity entity;
        entity.kind = fields[0] == "actor" ? EntityKind::actor : EntityKind::object;
        if(!scenario_detail::number(fields[1],entity.id) || !scenario_detail::number(fields[2],entity.map_id) ||
           !scenario_detail::number(fields[3],entity.position.x) || !scenario_detail::number(fields[4],entity.position.y) ||
           !scenario_detail::number(fields[5],entity.position.z)) {
            return fail(Error::record);
        }
        if(validation.place(entity) != MapEntityState::Placement::placed) { return fail(Error::invalid_entity); }
        result.entities.push_back(entity);
    }
    if(!header) { return {{},Error::header,result.line}; }
    return result;
}

} // map, ember
