/*
 * Copyright (c) 2024 - 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "CreateHelpers.h"
#include "Prototypes.h"
#include "Library.h"
#include "ServiceContext.h"
#include "ServiceRunner.h"
#include <banner/Banner.h>
#include <commands/Commands.h>
#include <logger/Logger.h>
#include <thread/Utility.h>
#include <shared/utility/ConsoleCommandHandler.h>
#include <shared/utility/cstring_view.hpp>
#include <shared/utility/CommandHelpers.h>
#include <shared/utility/LogConfig.h>
#include <shared/utility/Utility.h>
#include <shared/utility/polyfill/print>
#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/program_options.hpp>
#ifdef WITH_MIMALLOC
#include <mimalloc/mimalloc-new-delete.h>
#endif
#include <array>
#include <chrono>
#include <thread>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <utility>
#include <cstdio>

using namespace ember;
using namespace ember::fusion;
namespace opts = boost::program_options;

constexpr cstring_view app_name { "Fusion" };
std::unordered_map<std::string, ServiceRunner> runners;
// Providers first, consumers last, and reverse order on shutdown.
constexpr std::array local_order{"mdns", "account", "character", "world", "realm", "login"};

opts::variables_map parse_arguments(int, const char*[]);
int launch(const opts::variables_map&, commands::Command& root, log::Logger&);
void register_service_commands(commands::Command& root, log::Logger& logger);
void create_service_subcommands(commands::Command& root);
void stop_services();

Params glob_params{};

int main(int argc, const char* argv[]) try {
	thread::set_name("Main");
	print_banner(app_name);
	utility::set_window_title(app_name);

	auto args = parse_arguments(argc, argv);

	std::string prefix;

	if(args["console_log.prefixes"].as<bool>()) {
		prefix = args["console_log.prefix"].as<std::string>();
	}

	log::Logger logger(prefix);
	utility::configure_logger(logger, args);
	log::global_logger(logger);

	print_defaulted(args, logger);

	auto root = commands::create("root");
	create_service_subcommands(*root);
	utility::register_console_command_handler(root, logger);
	utility::register_common_commands(root, logger);

	auto theme_path = args["console_log.theme_path"].as<std::filesystem::path>();
	utility::register_theme_commands(root, logger, std::move(theme_path));

	register_service_commands(*root, logger);

	glob_params = Params {
		.args = &args,
		.logger = &logger,
		.local_world = args["lab.local_world"].as<bool>()
			? std::make_shared<map::LocalWorldBridge>() : nullptr,
	};

	const auto ret = launch(args, *root, logger);
	SLOG_INFO(logger, "{} terminated", app_name);
	return ret;
} catch(const std::exception& e) {
	std::println(stderr, "{}", e.what());
	return EXIT_FAILURE;
}

void create_service_subcommands(commands::Command& root) {
	for(const auto& lib : lib_props) {
		root.insert(std::string(lib.name))
			->description(
				std::format("{} service subcommands", lib.printable)
			);
	}
}

Params create_params(std::shared_ptr<commands::Command> registry) {
	return Params {
		.registry = std::move(registry),
		.args = glob_params.args,
		.logger = glob_params.logger,
		.local_world = glob_params.local_world,
	};
}

void service_start(const std::string& service, commands::Command& root, log::Logger& logger) {
	auto idx = string_to_idx(service);

	if(idx == ServiceIndex::service_invalid) {
		LOG_CONERR(logger, "Unrecognised service name, {}", service);
		return;
	}

	if(auto it = runners.find(service); it != runners.end()) {
		auto& [_, runner] = *it;

		if(!runner.is_stopped()) {
			LOG_CONERR(logger, "Service ({}) is already running", service);
			return;
		}
	}

	const auto params = create_params(root.view()->at(service));
	auto runner = create_runner(idx, params);

	LOG_CONSOLE(logger, "Starting {} service...", service);
	runner.run();
	runners.insert_or_assign(service, std::move(runner));
}

void service_stop(const std::string& service, log::Logger& logger) {
	auto it = runners.find(service);

	if(it == runners.end()) {
		LOG_CONERR(logger, R"(Service "{}" not found or not running)", service);
		return;
	}

	auto& [_, runner] = *it;

	if(runner.is_stopped()) {
		LOG_CONERR(logger, "Service is not running", service);
		return;
	}

	LOG_CONSOLE(logger, "Waiting for {} service to stop...", service);
	runner.stop();
	LOG_CONSOLE(logger, "Service stopped");

	destroy_service(runner.context());
	runners.erase(it);
}

void service_restart(const std::string& service, commands::Command& root, log::Logger& logger) {
	service_stop(service, logger);
	service_start(service, root, logger);
}

void register_service_commands(commands::Command& root, log::Logger& logger) {
	auto svc_cmd = root.insert("service")
		->description("Commands for service control");

	svc_cmd->insert("start")
		->argument<std::string>("service")
		->description("Start service (load library if shared)")
		->handler([&](const commands::Arguments& args) {
			service_start(args["service"].as<std::string>(), root, logger);
		});

	svc_cmd->insert("stop")
		->argument<std::string>("service")
		->description("Stop service (unload library if shared)")
		->handler([&logger](const commands::Arguments& args) {
			service_stop(args["service"].as<std::string>(), logger);
		});

	svc_cmd->insert("restart")
		->argument<std::string>("service")
		->description("Restart service (reload library if shared)")
		->handler([&](const commands::Arguments& args) {
			service_restart(args["service"].as<std::string>(), root, logger);
		});
}

int launch(const opts::variables_map& args, commands::Command& root, log::Logger& logger) try {
	// Start initial services, as specified in config
	for(const auto& service : lib_props) {
		const auto key = std::format("{}.active", service.name);

		if(auto it = args.find(key); it != args.end()) {
			if(auto& [_, v] = *it; !v.as<bool>()) {
				continue;
			}

			const auto commands = root.view();

			if(auto registry = commands->find(service.name); registry != commands->end()) {
				const auto params = create_params(registry->second);
				auto runner = create_runner(string_to_idx(service.name), params);
				runners.emplace(service.name, std::move(runner));
			} else {
				throw std::runtime_error("Missing command node");
			}
		}
	}

	// Install signal handling before waiting on any provider. Only the
	// main thread performs shutdown, including during local startup.
	boost::asio::io_context ioc;
	boost::asio::signal_set signals(ioc, SIGINT, SIGTERM);
	bool signal_received = false;
	signals.async_wait([&](auto error, auto signal) {
		if(!error) {
			SLOG_DEBUG(logger, "Received signal {}({})", utility::sig_str(signal), signal);
			signal_received = true;
			signals.clear();
		}
	});

	if(glob_params.local_world) {
		using namespace std::chrono_literals;
		for(const auto* name : local_order) {
			auto it = runners.find(name);
			if(it == runners.end()) {
				continue;
			}
			auto& runner = it->second;
			runner.run(true);
			const auto deadline = std::chrono::steady_clock::now() + 30s;
			// The provider must report actual service readiness, not just
			// thread creation, a guessed delay, or an external socket probe.
			while(!runner.startup_ready() && !runner.finished() &&
			      std::chrono::steady_clock::now() < deadline && !signal_received) {
				ioc.poll();
				std::this_thread::sleep_for(10ms);
			}
			if(signal_received) {
				stop_services();
				return EXIT_SUCCESS;
			}
			if(runner.finished() || !runner.startup_ready()) {
				SLOG_ERROR(logger, "Local Fusion startup failed: {} did not remain ready", name);
				stop_services();
				return EXIT_FAILURE;
			}
			SLOG_INFO(logger, "Local Fusion service ready: {}", name);
		}
		// All selected providers must still be alive before reporting success.
		for(const auto& runner : runners | std::views::values) {
			if(runner.finished()) {
				SLOG_ERROR(logger, "A local Fusion service exited during startup");
				stop_services();
				return EXIT_FAILURE;
			}
		}
		SLOG_INFO(logger, "Local Fusion startup complete");
	} else {
		for(auto& runner : runners | std::views::values) {
			runner.run();
		}
	}
	if(!signal_received) {
		ioc.run();
	}
	stop_services();
	return EXIT_SUCCESS;
} catch(const std::exception& e) {
	SLOG_FATAL(logger, e.what());
	stop_services();
	return EXIT_FAILURE;
}

void stop_services() {
	if(glob_params.local_world) {
		for(const auto* name : local_order | std::views::reverse) {
			if(auto it = runners.find(name); it != runners.end() && !it->second.is_stopped()) {
				it->second.stop();
				if(glob_params.logger) {
					SLOG_INFO(glob_params.logger, "Local Fusion service stopped: {}", name);
				}
			}
		}
	} else {
		for(auto& runner : runners | std::views::values) {
			runner.stop();
		}
	}
}

opts::variables_map parse_arguments(const int argc, const char* argv[]) {
	opts::options_description config_opts("Fusion configuration options");
	config_opts.add_options()
		("lab.local_world", opts::value<bool>()->default_value(false))
		("mdns.active", opts::value<bool>()->required())
		("mdns.config", opts::value<std::string>()->required())
		("mdns.prefix", opts::value<std::string>()->required())
		("mdns.file", opts::value<std::string>()->required())
		("account.active", opts::value<bool>()->required())
		("account.config", opts::value<std::string>()->required())
		("account.prefix", opts::value<std::string>()->required())
		("account.file", opts::value<std::string>()->required())
		("character.active", opts::value<bool>()->required())
		("character.config", opts::value<std::string>()->required())
		("character.prefix", opts::value<std::string>()->required())
		("character.file", opts::value<std::string>()->required())
		("realm.active", opts::value<bool>()->required())
		("realm.config", opts::value<std::string>()->required())
		("realm.prefix", opts::value<std::string>()->required())
		("realm.file", opts::value<std::string>()->required())
		("world.active", opts::value<bool>()->required())
		("world.config", opts::value<std::string>()->required())
		("world.prefix", opts::value<std::string>()->required())
		("world.file", opts::value<std::string>()->required())
		("login.active", opts::value<bool>()->required())
		("login.config", opts::value<std::string>()->required())
		("login.prefix", opts::value<std::string>()->required())
		("login.file", opts::value<std::string>()->required())
		("console_log.enable_input", opts::value<bool>()->required())
		("console_log.verbosity", opts::value<log::Severity>()->required())
		("console_log.filter_mask", opts::value<log::Filter>()->required())
		("console_log.colours", opts::value<bool>()->required())
		("console_log.prefixes", opts::value<bool>()->required())
		("console_log.prefix", opts::value<std::string>()->required())
		("console_log.prefix_width", opts::value<unsigned int>()->required())
		("console_log.no_bg", opts::value<bool>()->required())
		("console_log.theme", opts::value<log::posix::Theme>()->required())
		("console_log.theme_path", opts::value<std::filesystem::path>()->required())
		("console_log.win_ansi", opts::value<bool>()->required())
		("console_log.timestamp", opts::value<bool>()->required())
		("console_log.timestamp_format", opts::value<std::string>()->required())
		("console_log.history", opts::value<bool>()->required())
		("console_log.history_path", opts::value<std::filesystem::path>()->required())
		("remote_log.verbosity", opts::value<log::Severity>()->required())
		("remote_log.filter_mask", opts::value<log::Filter>()->required())
		("remote_log.service_name", opts::value<std::string>()->required())
		("remote_log.host", opts::value<std::string>()->required())
		("remote_log.port", opts::value<std::uint16_t>()->required())
		("file_log.verbosity", opts::value<log::Severity>()->required())
		("file_log.filter_mask", opts::value<log::Filter>()->required())
		("file_log.path", opts::value<std::string>()->required())
		("file_log.timestamp_format", opts::value<std::string>()->required())
		("file_log.mode", opts::value<std::string>()->required())
		("file_log.size_rotate", opts::value<std::uint32_t>()->required())
		("file_log.midnight_rotate", opts::value<bool>()->required())
		("file_log.timestamp", opts::value<bool>()->required())
		("file_log.severity", opts::value<bool>()->required());

	opts::options_description cmdline_opts("Command-line options");
	cmdline_opts.add_options()
		("help,h", "Displays a list of available options")
		("config,c", opts::value<std::string>(), "Path to the configuration file");

	cmdline_opts.add(config_opts);

	opts::positional_options_description pos;
	pos.add("config", 1);

	opts::variables_map options;
	opts::store(opts::command_line_parser(argc, argv).positional(pos).options(cmdline_opts).run(), options);

	if(options.count("help")) {
		std::cout << cmdline_opts;
		std::exit(EXIT_SUCCESS);
	}

	const auto& config_path = options.count("config")?
		options["config"].as<std::string>() : "fusion.conf";

	std::ifstream ifs(config_path);

	if(!ifs) {
		throw std::invalid_argument("Unable to open configuration file: " + config_path);
	}

	opts::store(opts::parse_config_file(ifs, config_opts), options);
	opts::notify(options);

	return options;
}