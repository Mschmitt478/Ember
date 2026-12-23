/*
 * Copyright (c) 2024 - 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "Service.h"
#include "ServiceContextImpl.h"
#include "MapRunner.h"
#include "MapPlayerHandoff.h"
#include "ScenarioSeed.h"
#include "LocalWorldBridge.h"
#include "DBCRequired.h"
#include "utilities/Utility.h"
#include "WorldRPCServer.h"
#include <logger/Logger.h>
#include <dbcreader/Reader.h>
#include <shared/utility/Utility.h>
#include <spark/Server.h>
#include <boost/program_options.hpp>
#include <boost/asio/post.hpp>
#ifdef WITH_MIMALLOC
#include <mimalloc/mimalloc-new-delete.h>
#endif
#include <thread>
#include <vector>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <cstdlib>

namespace opts = boost::program_options;

namespace ember::world {

Service::Service(log::Logger& logger, commands::Command& registry)
	: logger(logger)
	, registry(registry)
	, stop_flag(false) {}

int Service::run(const boost::program_options::variables_map& args) {
	const auto time = std::chrono::steady_clock::now();
	auto ctx = context.get();

	SLOG_INFO(logger, "Loading DBC data...");

	dbc::DiskLoader loader(args["dbc.path"].as<std::string>(), [&](auto message) {
		SLOG_DEBUG(logger, message);
	});

	ctx->dbcs = std::make_unique<dbc::Storage>(std::move(loader.load(dbcs_required)));

	SLOG_INFO(logger, "Resolving DBC references...");
	dbc::link(*ctx->dbcs);

	const auto tip = random_tip(ctx->dbcs->game_tips);

	if(!tip.empty()) {
		SLOG_INFO(logger, "Tip: {}", tip);
	}

	const auto& maps = args["world.map_id"].as<std::vector<std::int32_t>>();

	if(!validate_maps(maps, ctx->dbcs->map, logger)) {
		return EXIT_FAILURE;
	}

	SLOG_INFO(logger, "Serving as world server for maps:");
	print_maps(maps, ctx->dbcs->map, logger);

	map::PlayerState players(maps);
	const auto scenario_file = args["world.scenario_file"].as<std::string>();
	if(!scenario_file.empty()) {
		// Explicit local-only profile; fail before publishing the world or
		// opening listeners. Even a malformed tail cannot partially seed it.
		if(!local_world_) {
			SLOG_ERROR(logger, "Static scenario seed requires local world opt-in");
			return EXIT_FAILURE;
		}
		std::error_code ec;
		const auto status = std::filesystem::symlink_status(scenario_file, ec);
		if(ec || !std::filesystem::is_regular_file(status)) {
			SLOG_ERROR(logger, "Static scenario seed is not a regular file");
			return EXIT_FAILURE;
		}
		std::ifstream input(scenario_file, std::ios::binary);
		if(!input) {
			SLOG_ERROR(logger, "Static scenario seed could not be opened");
			return EXIT_FAILURE;
		}
		const auto seed = map::parse_scenario_seed(input, maps);
		if(!seed.valid()) {
			SLOG_ERROR(logger, "Static scenario seed rejected at line {}", seed.line);
			return EXIT_FAILURE;
		}
		for(const auto& entity : seed.entities) {
			if(players.place_entity(entity) != map::MapEntityState::Placement::placed) {
				SLOG_ERROR(logger, "Static scenario seed placement failed");
				return EXIT_FAILURE;
			}
		}
		if(seed.objective && !players.configure_objective(*seed.objective)) {
			SLOG_ERROR(logger, "Static scenario objective placement failed");
			return EXIT_FAILURE;
		}
		SLOG_INFO(logger, "Local static scenario loaded {} synthetic entities", seed.entities.size());
	}
	auto handoff = std::make_shared<map::PlayerHandoff>();
	auto binding = local_world_ ? local_world_->publish(handoff) : nullptr;
	if(local_world_ && !binding) {
		SLOG_ERROR(logger, "Another world already owns the local bridge");
		return EXIT_FAILURE;
	}
	if(binding) {
		SLOG_INFO(logger, "Local world bridge published");
	}

	// temporary bits
	const auto interface = args["spark.address"].as<std::string>();
	const auto port = args["spark.port"].as<std::uint16_t>();

	ctx->spark = std::make_unique<spark::Server>(ioc, app_name, interface, port, logger);
	ctx->world_rpc_service = std::make_unique<WorldRPCServer>(*ctx->spark, logger);

	std::jthread thread(&boost::asio::io_context::run, &ioc);
	// end of temporary bits

	// All done setting up
	SLOG_INFO(logger, "{} started successfully in {}", app_name, utility::time_elapsed_format(time));
	start_time = time;

	map::run(logger, stop_flag, players, *handoff, [this] { mark_startup_ready(); });
	binding.reset();

	// temp bits again
	boost::asio::post(ioc, [&] {
		ctx->spark->shutdown();
		ctx->spark->deregister_handler(*ctx->world_rpc_service);
	});
	thread.join();
	SLOG_INFO(logger, "{} terminated", app_name);
	return EXIT_SUCCESS;
}

void Service::set_local_world_bridge(std::shared_ptr<map::LocalWorldBridge> bridge) {
	local_world_ = std::move(bridge);
}

void Service::stop() {
	stop_flag.store(true, std::memory_order_relaxed);
}

Service::~Service() {
	stop();
}

opts::options_description Service::options() {
	opts::options_description opts;
	opts.add_options()
		("database.min_connections", opts::value<unsigned short>()->required())
		("database.max_connections", opts::value<unsigned short>()->required())
		("database.config_path", opts::value<std::string>()->required())
		("network.interface", opts::value<std::string>()->required())
		("network.port", opts::value<std::uint16_t>()->required())
		("network.tcp_no_delay", opts::value<bool>()->required())
		("dbc.path", opts::value<std::string>()->required())
		("spark.address", opts::value<std::string>()->required())
		("spark.port", opts::value<std::uint16_t>()->required())
		("nsd.host", opts::value<std::string>()->required())
		("nsd.port", opts::value<std::uint16_t>()->required())
		("world.id", opts::value<std::uint32_t>()->required())
		("world.map_id", opts::value<std::vector<std::int32_t>>()->required())
		("world.scenario_file", opts::value<std::string>()->default_value(""));
	return opts;
}

extern "C" {

EMBER_EXPORT_SERVICE Service* create_world(log::Logger& logger, commands::Command& registry) {
	return new Service(logger, registry);
}

EMBER_EXPORT_SERVICE void destroy_world(Service* service) {
	delete service;
}

} // extern "C"

} // world, ember