/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <CharacterClientStub.h>
#include <world/MapPlayerHandoff.h>
#include <world/MapRunner.h>
#include <array>
#include <atomic>
#include <limits>
#include <optional>
#include <thread>
#include <logger/Logger.h>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <expected>
#include <iostream>
#include <memory>

namespace {
namespace rpc = ember::rpc::Character;
namespace spark = ember::spark;

using ember::map::SpawnPosition;
constexpr std::int32_t fixture_map = 4242;
constexpr SpawnPosition fixture_position{12.5f, -34.25f, 56.75f, 1.25f};

struct Arrival {
	std::uint64_t id;
	std::int32_t map_id;
	SpawnPosition position;
};

class Probe final : public ember::services::CharacterClient {
	boost::asio::io_context& io_;
	bool done_ = false;
	bool passed_ = false;
	std::optional<Arrival> arrival_;

	void finish(bool passed, const char* detail) {
		if(done_) {
			return;
		}
		done_ = true;
		passed_ = passed;
		(passed ? std::cout : std::cerr) << detail << '\n';
		io_.stop();
	}

public:
	Probe(spark::Server& server, boost::asio::io_context& io)
		: CharacterClient(server), io_(io) {}

	void start() { connect("127.0.0.1", 16011); }

	void on_link_up(const spark::Link& link) override {
		rpc::RetrieveT request { .account_id = 9101, .realm_id = 1 };
		send<rpc::RetrieveResponse>(request, link, [this](
		    const spark::Link&, std::expected<const rpc::RetrieveResponse*, spark::Result> result) {
			if(!result || (*result)->status() != rpc::Status::ok) {
				finish(false, "Character-list RPC did not return success.");
				return;
			}
			const auto* rows = (*result)->characters();
			if(!rows || rows->size() != 1) {
				finish(false, "Expected exactly one synthetic character.");
				return;
			}
			const auto* row = rows->Get(0);
			if(row->id() != 9201 || !row->name() || row->name()->str() != "Fixtureton"
			   || row->level() != 7 || row->race() != 1 || row->class_() != 1) {
				finish(false, "Returned character did not match the seeded values.");
				return;
			}
			const SpawnPosition position{row->x(), row->y(), row->z(), row->orientation()};
			if(row->map() != fixture_map || position != fixture_position) {
				finish(false, "Returned spawn location did not match the seeded values.");
				return;
			}
			// Copy before the response buffer is released. No map work runs
			// in this network callback.
			arrival_ = Arrival{row->id(), static_cast<std::int32_t>(row->map()), position};
			finish(true, "Character list returned Fixtureton (level 7) from MySQL.");
		});
	}

	void on_link_down(const spark::Link&) override {
		finish(false, "Character service disconnected before completing the request.");
	}

	void connect_failed(std::string_view, std::uint16_t) override {
		finish(false, "Could not open the character-service channel.");
	}

	bool passed() const { return passed_; }
	bool done() const { return done_; }
	std::optional<Arrival> arrival() const { return arrival_; }
};

// Lab-only caller: an already retrieved synthetic roster row. No external
// world listener, no real-player admission and no changes to RPC handlers.
bool replay_arrival(ember::log::Logger& logger, const Arrival& arrival) {
	using namespace std::chrono_literals;
	using ember::map::PlayerState;
	using ember::map::PlayerHandoff;
	using Result = PlayerHandoff::Result;
	constexpr std::array maps{fixture_map};
	PlayerState players(maps);
	PlayerHandoff handoff;
	std::atomic_bool stop(false);
	std::jthread runner([&](std::stop_token token) {
		std::stop_callback on_stop(token, [&] { stop.store(true, std::memory_order_relaxed); });
		ember::map::run(logger, stop, players, handoff);
	});
	const auto expect = [](std::future<Result> reply, Result result) {
		return reply.wait_for(2s) == std::future_status::ready && reply.get() == result;
	};

	const auto bad_position = SpawnPosition{std::numeric_limits<float>::quiet_NaN(), 0, 0, 0};
	const bool accepted =
		expect(handoff.enter(arrival.map_id, arrival.id, arrival.position), Result::attached) &&
		expect(handoff.enter(arrival.map_id, arrival.id, {}), Result::already_owned) &&
		expect(handoff.enter(arrival.map_id, arrival.id + 1, bad_position), Result::invalid_position) &&
		expect(handoff.enter(arrival.map_id + 1, arrival.id + 2, arrival.position), Result::unknown_map);

	runner.request_stop();
	runner.join();
	// Only after the owning thread stops may the fixture inspect its state.
	const auto player = players.find(arrival.id);
	if(!accepted || !player || player->map_id != arrival.map_id ||
	   player->position != arrival.position || player->updates == 0 || players.size() != 1) {
		std::cerr << "Spawn handoff or map-state verification failed.\n";
		return false;
	}
	std::cout << "Map runner owns character " << arrival.id << " on map " << player->map_id
	          << " at (" << player->position.x << ", " << player->position.y << ", "
	          << player->position.z << "), orientation " << player->position.orientation << ".\n"
	          << "PASS: DB-backed spawn reached the real map runner; duplicate and invalid arrivals refused.\n";
	return true;
}
}

int main() try {
	ember::log::Logger logger;
	boost::asio::io_context io(1);
	std::unique_ptr<Probe> probe;
	spark::Server server(io, "Ember character-list fixture", "127.0.0.1", 0, logger);
	probe = std::make_unique<Probe>(server, io);
	probe->start();
	io.run_for(std::chrono::seconds(6));
	if(!probe->done()) {
		std::cerr << "Timed out waiting for the character-list RPC.\n";
	}
	const auto arrival = probe->arrival();
	return probe->passed() && arrival && replay_arrival(logger, *arrival) ? 0 : 1;
} catch(const std::exception& e) {
	std::cerr << "Character-list probe failed: " << e.what() << '\n';
	return 1;
}
