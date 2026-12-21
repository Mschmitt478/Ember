/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <CharacterClientStub.h>
#include <logger/Logger.h>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <expected>
#include <iostream>
#include <memory>

namespace {
namespace rpc = ember::rpc::Character;
namespace spark = ember::spark;

class Probe final : public ember::services::CharacterClient {
	boost::asio::io_context& io_;
	bool done_ = false;
	bool passed_ = false;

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
};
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
	return probe->passed() ? 0 : 1;
} catch(const std::exception& e) {
	std::cerr << "Character-list probe failed: " << e.what() << '\n';
	return 1;
}
