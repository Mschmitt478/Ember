/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <CharacterClientStub.h>
#include <character/InitHelpers.h>
#include <shared/database/daos/CharacterDAO.h>
#include <realm/states/LocalPlayerEntry.h>
#include <realm/states/LocalMovement.h>
#include <realm/states/LocalInitialState.h>
#include <protocol/client/MoveStartForward.h>
#include <protocol/client/MoveHeartbeat.h>
#include <protocol/client/MoveStop.h>
#include <world/MapPlayerHandoff.h>
#include <world/MapRunner.h>
#include <protocol/server/UpdateObject.h>
#include <protocol/server/LoginVerifyWorld.h>
#include <spark/buffers/BinaryStream.h>
#include <spark/buffers/BufferAdaptor.h>
#include <bit>
#include <vector>
#include <array>
#include <algorithm>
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
constexpr SpawnPosition solo_saved{-8945.f, -130.f, 83.5f, 1.25f};

struct Arrival {
	std::uint64_t id;
	std::int32_t map_id;
	SpawnPosition position;
	std::uint8_t race, class_id, gender, level;
	ember::Character character;
};

class Probe final : public ember::services::CharacterClient {
	boost::asio::io_context& io_;
	bool done_ = false;
	bool passed_ = false;
	std::optional<Arrival> arrival_;
	bool solo_;
	bool restored_;
	bool resume_solo_;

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
	Probe(spark::Server& server, boost::asio::io_context& io, bool solo, bool restored = false, bool resume_solo = false)
		: CharacterClient(server), io_(io), solo_(solo), restored_(restored), resume_solo_(resume_solo) {}

	void start() { connect("127.0.0.1", solo_ ? 6001 : 16011); }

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
			const auto expected_name = solo_ ? "Emberwalker" : "Fixtureton";
			const auto expected_level = solo_ ? 1 : 7;
			const auto expected_map = solo_ ? 0 : fixture_map;
			const SpawnPosition expected_position = restored_ ? (solo_ ? solo_saved : SpawnPosition{15.5f, -30.25f, 56.75f, 2.f}) : solo_ ?
				SpawnPosition{-8949.9501953125f, -132.4929962158203f, 83.53119659423828f, 0.f} : fixture_position;
			if(row->id() != 9201 || row->account_id() != 9101 || row->realm_id() != 1 || !row->name() ||
			   row->name()->str() != expected_name ||
			   row->level() != expected_level || row->race() != 1 || row->class_() != 1) {
				std::cerr << "Fixture identity returned: character=" << row->id()
				          << ", account=" << row->account_id() << ", realm=" << row->realm_id() << '\n';
				finish(false, "Returned character did not match the seeded values.");
				return;
			}
			const SpawnPosition position{row->x(), row->y(), row->z(), row->orientation()};
			if(row->map() != static_cast<std::uint32_t>(expected_map) ||
               (!resume_solo_ && position != expected_position) ||
               !std::isfinite(position.x) || !std::isfinite(position.y) ||
               !std::isfinite(position.z) || !std::isfinite(position.orientation)) {
				finish(false, "Returned spawn location did not match the seeded values.");
				return;
			}
			// Copy before the response buffer is released. No map work runs
			// in this network callback.
			ember::Character character{};
			character.id = row->id();
			character.name = row->name()->str();
			character.account_id = row->account_id();
			character.realm_id = row->realm_id();
			character.map = row->map();
			character.zone = row->zone();
			character.position = {row->x(), row->y(), row->z()};
			character.orientation = row->orientation();
			character.race = row->race();
			character.class_ = row->class_();
			character.gender = row->gender();
			character.level = row->level();
			character.flags = static_cast<ember::Character::Flags>(row->flags());
			arrival_ = Arrival{row->id(), static_cast<std::int32_t>(row->map()), position,
			                   row->race(), row->class_(), row->gender(), row->level(), std::move(character)};
			finish(true, solo_ ? "PASS: combined solo server returned Emberwalker (level 1) at map 0 from MySQL. No login." :
			       "Character list returned Fixtureton (level 7) from MySQL.");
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

// Exercise the exact outbound sequence used in the live realm. Compare
// opcode order and payload dimensions against the vanilla schema contract,
// including the zero-valued empty UI state and the actual bind coordinates.
bool verify_initial_state(const ember::protocol::server::PlayerSpawn& spawn,
                          std::uint32_t zone) {
    using namespace ember::protocol;
    using OP = ServerOpcode;
    constexpr std::array opcodes{
        OP::smsg_login_verify_world, OP::smsg_account_data_times,
        OP::smsg_set_rest_start, OP::smsg_bindpointupdate,
        OP::smsg_tutorial_flags, OP::smsg_initial_spells,
        OP::smsg_action_buttons, OP::smsg_initialize_factions,
        OP::smsg_login_settimespeed, OP::smsg_update_object
    };
    constexpr std::array<std::size_t, 10> sizes{20, 128, 4, 20, 32, 5, 480, 324, 8, 132};
    constexpr std::uint32_t clock = 0x12345678;
    std::size_t index = 0;
    bool valid = true;
    const auto empty = [](const auto& bytes, std::size_t from = 0) {
        return std::all_of(bytes.begin() + from, bytes.end(), [](auto v) { return v == 0; });
    };
    const auto le32 = [](const auto& bytes, std::size_t offset) {
        std::uint32_t value = 0;
        for(std::size_t i = 0; i < 4; ++i) {
            value |= static_cast<std::uint32_t>(bytes.at(offset+i)) << (i*8);
        }
        return value;
    };
    auto capture = [&](auto& packet) {
        std::vector<std::uint8_t> bytes;
        spark::io::BufferAdaptor buffer(bytes);
        spark::io::BinaryStream stream(buffer, spark::io::endian::little);
        if(index >= sizes.size() || packet.opcode != opcodes[index] ||
           !packet->write_to_stream(stream) || bytes.size() != sizes[index]) {
            valid = false;
            return;
        }
        switch(index) {
            case 1: case 2: case 4: case 5: case 6:
                valid &= empty(bytes);
                break;
            case 3:
                valid &= le32(bytes, 0) == std::bit_cast<std::uint32_t>(spawn.x) &&
                         le32(bytes, 4) == std::bit_cast<std::uint32_t>(spawn.y) &&
                         le32(bytes, 8) == std::bit_cast<std::uint32_t>(spawn.z) &&
                         le32(bytes, 12) == spawn.map && le32(bytes, 16) == zone;
                break;
            case 7:
                valid &= le32(bytes, 0) == 64 && empty(bytes, 4);
                break;
            case 8:
                valid &= le32(bytes, 0) == clock &&
                         le32(bytes, 4) == std::bit_cast<std::uint32_t>(0.01666667f);
                break;
            default: break;
        }
        ++index;
    };
    if(!ember::realm::world_enter::emit_local_initial_state(spawn, zone, clock, capture) ||
       !valid || index != sizes.size()) {
        return false;
    }
    auto invalid = spawn;
    invalid.guid = 0;
    return !ember::realm::world_enter::emit_local_initial_state(invalid, zone, clock, capture) &&
           index == sizes.size() && valid;
}

// Encode real outgoing payloads from a known synthetic roster identity and
// the exact position observed on the owning map thread. Fixture appearance
// values below are not a general DBC appearance loader or live admission.
bool verify_spawn_packets(const Arrival& arrival, const ember::map::PlayerState::Player& owned) {
    using namespace ember::protocol;
    const server::PlayerSpawn spawn{
        arrival.id, static_cast<std::uint32_t>(owned.map_id),
        owned.position.x, owned.position.y, owned.position.z, owned.position.orientation,
        73, 110, arrival.level, 1, arrival.race, arrival.class_id, arrival.gender, 1, 49, 49
    };
    smsg_login_verify_world verify;
    smsg_create_player_object object;
    object->player = spawn;
    if(!server::populate_login_verify(verify.payload, spawn)) {
        return false;
    }
    std::vector<std::uint8_t> verify_bytes, object_bytes;
    spark::io::BufferAdaptor verify_buffer(verify_bytes);
    spark::io::BinaryStream verify_stream(verify_buffer, spark::io::endian::little);
    spark::io::BufferAdaptor object_buffer(object_bytes);
    spark::io::BinaryStream object_stream(object_buffer, spark::io::endian::little);
    if(!verify->write_to_stream(verify_stream) || !object->write_to_stream(object_stream) ||
       verify_bytes.size() != 20 || object_bytes.size() != 132) {
        return false;
    }
    const auto le = [](const auto& bytes, std::size_t offset, std::size_t width) {
        std::uint64_t value = 0;
        for(std::size_t i = 0; i < width; ++i) {
            value |= static_cast<std::uint64_t>(bytes.at(offset + i)) << (i * 8);
        }
        return value;
    };
    if(le(verify_bytes, 0, 4) != spawn.map ||
       le(object_bytes, 88, 8) != spawn.guid ||
       object_bytes[6] != 3 || le(object_bytes, 7, 2) != spawn.guid ||
       le(object_bytes, 112, 4) != arrival.level ||
       le(object_bytes, 120, 4) != 0x01000101u) {
        return false;
    }
    // Verify all four coordinates independently against the authoritative
    // snapshot, not only against each other.
    const std::array values{spawn.x, spawn.y, spawn.z, spawn.orientation};
    for(std::size_t i = 0; i < values.size(); ++i) {
        const auto bits = std::bit_cast<std::uint32_t>(values[i]);
        if(le(verify_bytes, 4 + 4*i, 4) != bits ||
           le(object_bytes, 19 + 4*i, 4) != bits) {
            return false;
        }
    }
    std::cout << "PASS: encoded server world verification and self-create packets for roster character "
              << spawn.guid << " at map " << spawn.map << " (" << spawn.x << ", " << spawn.y
              << ", " << spawn.z << "), level " << spawn.level << "; no client.\n";
    return true;
}

// Exercise the production movement decoder through generated 5875 packet
// payloads, not a direct coordinate-only map command.
template<class Packet>
bool replay_motion(ember::realm::world_enter::LocalPlayerEntry& entry,
                   ember::protocol::MovementFlags flags, SpawnPosition position) {
    using namespace std::chrono_literals;
    using namespace ember::realm::world_enter;
    Packet outgoing{};
    outgoing->info.flags = flags;
    outgoing->info.timestamp = 100;
    outgoing->info.position.x = position.x;
    outgoing->info.position.y = position.y;
    outgoing->info.position.z = position.z;
    outgoing->info.orientation = position.orientation;
    outgoing->info.fall_time = 0.f;
    std::vector<std::uint8_t> bytes;
    spark::io::BufferAdaptor buffer(bytes);
    spark::io::BinaryStream writer(buffer, spark::io::endian::little);
    if(!outgoing->write_to_stream(writer) || bytes.size() != 28) {
        return false;
    }
    // A short read must fail using the ordinary production decoder.
    spark::io::BufferAdaptor short_buffer(bytes);
    spark::io::BinaryStream short_reader(short_buffer, bytes.size() - 1, spark::io::no_throw, spark::io::endian::little);
    if(decode_local_movement<Packet>(short_reader)) {
        return false;
    }
    spark::io::BufferAdaptor complete(bytes);
    spark::io::BinaryStream reader(complete, bytes.size(), spark::io::no_throw, spark::io::endian::little);
    auto decoded = decode_local_movement<Packet>(reader);
    if(!decoded || !*decoded || **decoded != position || !entry.queue_position(**decoded)) {
        return false;
    }
    const auto before = entry.accepted_moves();
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    auto result = entry.poll_movement();
    while(result == LocalPlayerEntry::Motion::pending && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms);
        result = entry.poll_movement();
    }
    return result == LocalPlayerEntry::Motion::idle && entry.accepted_moves() == before + 1 &&
           entry.acknowledged_position() == position;
}

// Lab-only caller: an already retrieved synthetic roster row. No external
// world listener, no real-player admission and no changes to RPC handlers.
bool replay_arrival(ember::log::Logger& logger, const Arrival& arrival,
                    const std::shared_ptr<ember::map::LocalPositionWriter>& writer = {}) {
	using namespace std::chrono_literals;
	using ember::map::PlayerState;
	using ember::map::PlayerHandoff;
	using Result = PlayerHandoff::Result;
	constexpr std::array maps{fixture_map};
	PlayerState players(maps);
	auto handoff = std::make_shared<PlayerHandoff>();
	std::atomic_bool stop(false);
	std::jthread runner([&](std::stop_token token) {
		std::stop_callback on_stop(token, [&] { stop.store(true, std::memory_order_relaxed); });
		ember::map::run(logger, stop, players, *handoff);
	});
	const auto expect = [](std::future<PlayerHandoff::Reply> reply, Result result) {
		return reply.wait_for(2s) == std::future_status::ready && reply.get().status == result;
	};

	const auto bad_position = SpawnPosition{std::numeric_limits<float>::quiet_NaN(), 0, 0, 0};
	const bool accepted =
		expect(handoff->enter(arrival.map_id, arrival.id, arrival.position), Result::attached) &&
		expect(handoff->enter(arrival.map_id, arrival.id, {}), Result::already_owned) &&
		expect(handoff->enter(arrival.map_id, arrival.id + 1, bad_position), Result::invalid_position) &&
		expect(handoff->enter(arrival.map_id + 1, arrival.id + 2, arrival.position), Result::unknown_map);

	// The first leave snapshots the exact original location on the owning
	// thread. Re-enter, update the same map, and capture the final state.
	auto first_leave = handoff->leave(arrival.id);
	if(first_leave.wait_for(2s) != std::future_status::ready) {
		std::cerr << "Timed out waiting for initial departure.\n";
		return false;
	}
	const auto initial = first_leave.get();
	if(!accepted || initial.status != Result::detached || !initial.departure ||
	   initial.departure->map_id != arrival.map_id ||
	   initial.departure->position != arrival.position || initial.departure->updates == 0) {
		std::cerr << "Spawn handoff or map-state verification failed.\n";
		return false;
	}
	std::cout << "Map runner owns character " << arrival.id << " on map " << initial.departure->map_id
	          << " at (" << initial.departure->position.x << ", " << initial.departure->position.y << ", "
	          << initial.departure->position.z << "), orientation " << initial.departure->position.orientation << ".\n"
	          << "PASS: DB-backed spawn reached the real map runner; duplicate and invalid arrivals refused.\n";

	// Use the exact production realm helper with a copy of the genuine
	// database roster row. It waits asynchronously for the running map.
	using namespace ember::realm::world_enter;
	const std::array roster{arrival.character};
	auto selected = select_local_character(roster, arrival.id, 9101, 1);
	if(!selected || select_local_character(roster, arrival.id, 9102, 1)) {
		return false;
	}
	{
		LocalPlayerEntry local(handoff, *selected);
		const auto deadline = std::chrono::steady_clock::now() + 2s;
		auto status = local.poll();
		while(status == LocalPlayerEntry::Poll::pending && std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(10ms);
			status = local.poll();
		}
		if(status != LocalPlayerEntry::Poll::ready) {
			return false;
		}
		const auto& spawn = local.spawn();
		ember::protocol::smsg_login_verify_world verify;
		ember::protocol::smsg_create_player_object create;
		create->player = spawn;
		if(spawn.guid != arrival.id || spawn.map != static_cast<std::uint32_t>(arrival.map_id) ||
		   spawn.x != arrival.position.x || spawn.y != arrival.position.y || spawn.z != arrival.position.z ||
		   spawn.orientation != arrival.position.orientation || spawn.level != arrival.level ||
		   !ember::protocol::server::populate_login_verify(verify.payload, spawn)) {
			return false;
		}
		std::vector<std::uint8_t> bytes;
		spark::io::BufferAdaptor buffer(bytes);
		spark::io::BinaryStream stream(buffer, spark::io::endian::little);
		if(!verify->write_to_stream(stream) || !create->write_to_stream(stream) || bytes.size() != 152) {
			return false;
		}
		std::cout << "PASS: production realm entry helper used the live roster and map acknowledgment to encode initial packets. No client login.\n";
        if(!verify_initial_state(spawn, local.character().zone) || !verify_initial_state(spawn, 12)) {
            std::cerr << "Initial world gameplay payload sequence mismatch.\n";
            return false;
        }
        std::cout << "PASS: production local entry emitted ten ordered 5875 gameplay payloads with temporary bind, empty spell/action state, 64 reputation slots and self-create. No client.\n";
        using namespace ember::protocol;
        constexpr SpawnPosition forward{13.5f, -33.25f, 56.75f, 1.5f};
        constexpr SpawnPosition heartbeat{14.5f, -31.25f, 56.75f, 1.75f};
        constexpr SpawnPosition stop_position{15.5f, -30.25f, 56.75f, 2.f};
        if(!replay_motion<msg_move_start_forward_c>(local, MovementFlags::mf_forward, forward) ||
           !replay_motion<msg_move_heartbeat_c>(local, MovementFlags::mf_forward, heartbeat) ||
           !replay_motion<msg_move_stop_c>(local, MovementFlags::mf_none, stop_position)) {
            std::cerr << "Production movement payload replay failed.\n";
            return false;
        }
        std::cout << "PASS: decoded 5875 forward, heartbeat and stop packets and map acknowledged three positions; final (15.5, -30.25, 56.75). No client.\n";
        if(writer) {
            // This is the same asynchronous logout helper called by the
            // realm after normal client logout, with the real scoped DAO.
            local.begin_logout();
            if(local.queue_position({99,99,99,0})) {
                return false;
            }
            const auto deadline = std::chrono::steady_clock::now() + 8s;
            auto result = local.poll_logout(writer);
            while(result == LocalPlayerEntry::Logout::pending && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(10ms);
                result = local.poll_logout(writer);
            }
            if(result != LocalPlayerEntry::Logout::saved) {
                std::cerr << "Database position checkpoint failed.\n";
                return false;
            }
            std::cout << "PASS: production logout helper committed the map-acknowledged position to the disposable database. No client.\n";
        }


	}

	constexpr SpawnPosition destination{15.5f, -30.25f, 56.75f, 2.0f};
	if(!expect(handoff->enter(arrival.map_id, arrival.id, initial.departure->position), Result::attached) ||
	   !expect(handoff->move(arrival.map_id, arrival.id, destination), Result::moved) ||
	   !expect(handoff->move(arrival.map_id + 1, arrival.id, {}), Result::wrong_map) ||
	   !expect(handoff->move(arrival.map_id, arrival.id, bad_position), Result::invalid_position)) {
		std::cerr << "Position update or rejection failed.\n";
		return false;
	}
	auto leave = handoff->leave(arrival.id);
	if(leave.wait_for(2s) != std::future_status::ready) {
		std::cerr << "Timed out waiting for departure snapshot.\n";
		return false;
	}
	const auto departed = leave.get();
	if(departed.status != Result::detached || !departed.departure ||
	   departed.departure->map_id != arrival.map_id || departed.departure->position != destination ||
	   !expect(handoff->move(arrival.map_id, arrival.id, {}), Result::not_owned) ||
	   !expect(handoff->leave(arrival.id), Result::not_owned)) {
		std::cerr << "Departure did not preserve the final position and release ownership.\n";
		return false;
	}
	if(!expect(handoff->enter(departed.departure->map_id, arrival.id, departed.departure->position),
	           Result::attached)) {
		std::cerr << "Re-entry from the in-memory departure snapshot failed.\n";
		return false;
	}
	runner.request_stop();
	runner.join();
	const auto player = players.find(arrival.id);
	if(!player || player->map_id != arrival.map_id || player->position != destination ||
	   player->updates == 0 || players.size() != 1) {
		std::cerr << "Re-entry did not restore the captured position.\n";
		return false;
	}
	if(!verify_spawn_packets(arrival, *player)) {
		std::cerr << "Player packet verification failed.\n";
		return false;
	}
	std::cout << "Map runner moved character " << arrival.id << " to (" << player->position.x << ", "
	          << player->position.y << ", " << player->position.z << "), orientation " << player->position.orientation << ".\n"
	          << "PASS: departure released ownership and re-entry used the captured position; no database save.\n";
	return true;
}
bool save_solo(ember::log::Logger& logger, const Arrival& arrival, const std::shared_ptr<ember::map::LocalPositionWriter>& writer,
               bool disconnect, bool periodic) {
    using namespace std::chrono_literals;
    using namespace ember::realm::world_enter;
    using namespace ember::protocol;
    const std::array maps{arrival.map_id};
    ember::map::PlayerState players(maps);
    auto mailbox = std::make_shared<ember::map::PlayerHandoff>();
    std::atomic_bool stop(false);
    std::jthread runner([&](std::stop_token token) {
        std::stop_callback on_stop(token, [&] { stop.store(true, std::memory_order_relaxed); });
        ember::map::run(logger, stop, players, *mailbox);
    });
    const std::array roster{arrival.character};
    auto selected = select_local_character(roster, arrival.id, 9101, 1);
    if(!selected) { return false; }
    std::optional<LocalPlayerEntry> local(std::in_place, mailbox, *selected);
    auto deadline = std::chrono::steady_clock::now() + 2s;
    auto entry = local->poll();
    while(entry == LocalPlayerEntry::Poll::pending && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms); entry = local->poll();
    }
    if(entry != LocalPlayerEntry::Poll::ready ||
       !replay_motion<msg_move_start_forward_c>(*local, MovementFlags::mf_forward, solo_saved) ||
       !replay_motion<msg_move_stop_c>(*local, MovementFlags::mf_none, solo_saved)) {
        return false;
    }
    if(periodic) {
        const auto due = std::chrono::steady_clock::now() + LocalPlayerEntry::checkpoint_interval + 1s;
        using Checkpoint = LocalPlayerEntry::Checkpoint;
        if(local->poll_checkpoint(writer, due) != Checkpoint::pending) { return false; }
        auto result = local->poll_checkpoint(writer, due);
        const auto finish = std::chrono::steady_clock::now() + 8s;
        while(result == Checkpoint::pending && std::chrono::steady_clock::now() < finish) {
            std::this_thread::sleep_for(10ms);
            result = local->poll_checkpoint(writer, due);
        }
        if(result != Checkpoint::saved || local->checkpoint_pending_or_dirty()) { return false; }
        if(!replay_motion<msg_move_start_forward_c>(*local, MovementFlags::mf_forward,
                {solo_saved.x + 10, solo_saved.y, solo_saved.z, solo_saved.orientation})) {
            return false;
        }
        // Model loss of the session without logout or disconnect checkpoint.
        // Cold database restart must restore the earlier periodic commit,
        // not any movement accepted only in memory after it.
        local.reset();
        std::cout << "PASS: periodic checkpoint committed before synthetic session loss; later unpersisted position discarded. No client.\n";
        return true;
    }
    if(disconnect) {
        // Submit another unacknowledged coordinate, then release the realm
        // session. The writer must commit the last observed map position.
        if(!local->queue_position({solo_saved.x + 10, solo_saved.y, solo_saved.z, solo_saved.orientation})) {
            return false;
        }
        auto save = local->checkpoint_on_disconnect(writer);
        local.reset();
        if(!save.valid() || save.wait_for(8s) != std::future_status::ready ||
           save.get() != ember::map::LocalPositionWriter::Result::saved) {
            return false;
        }
        std::cout << "PASS: disconnected synthetic solo session committed only the last observed map position. No client.\n";
        return true;
    }
    local->begin_logout();
    deadline = std::chrono::steady_clock::now() + 8s;
    auto logout = local->poll_logout(writer);
    while(logout == LocalPlayerEntry::Logout::pending && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms); logout = local->poll_logout(writer);
    }
    if(logout != LocalPlayerEntry::Logout::saved) { return false; }
    std::cout << "PASS: synthetic solo roster moved and committed final location through the production logout helper. No client.\n";
    return true;
}

}

int main(int argc, char** argv) try {
	const std::string_view mode = argc == 2 ? argv[1] : "";
	const bool solo_disconnect = mode == "--solo-disconnect";
	const bool solo_periodic = mode == "--solo-periodic";
	const bool solo_persist = mode == "--solo-persist" || solo_disconnect || solo_periodic;
    const bool resume_solo = mode == "--solo-resume";
    const bool solo = mode == "--solo" || solo_persist || resume_solo || mode == "--solo-restored";
	const bool persist = mode == "--persist" || solo_persist;
	const bool restored = mode == "--restored" || mode == "--solo-restored";
	if(argc != 1 && !solo && !persist && !restored) {
		return 1;
	}
	ember::log::Logger logger;
	boost::asio::io_context io(1);
	std::unique_ptr<Probe> probe;
	spark::Server server(io, "Ember character-list fixture", "127.0.0.1", 0, logger);
	probe = std::make_unique<Probe>(server, io, solo, restored, resume_solo);
	probe->start();
	io.run_for(std::chrono::seconds(6));
	if(!probe->done()) {
		std::cerr << "Timed out waiting for the character-list RPC.\n";
	}
	const auto arrival = probe->arrival();
    if(!probe->passed() || !arrival) {
        return 1;
    }
    if(solo && !solo_persist) {
        if(restored) {
            std::cout << "PASS: cold full-stack solo roster returned the exact saved position. No client.\n";
        }
        return 0;
    }
    if(restored) {
        std::cout << "PASS: cold Character Service retrieved the saved position from MySQL. No client.\n";
        return replay_arrival(logger, *arrival) ? 0 : 1;
    }
    if(!persist) {
        return replay_arrival(logger, *arrival) ? 0 : 1;
    }
    // The fixture config exists only inside the disposable no-network boot;
    // never accept an arbitrary external DB connection from this probe.
    boost::program_options::variables_map config;
    using boost::program_options::variable_value;
    config.insert({"database.config_path", variable_value(std::string("mysql.conf"), false)});
    config.insert({"database.min_connections", variable_value(static_cast<unsigned short>(1), false)});
    config.insert({"database.max_connections", variable_value(static_cast<unsigned short>(1), false)});
    auto pool = ember::character::init_database(config, logger);
    auto dao = ember::dal::character_dao(pool.get());
    auto writer = std::make_shared<ember::map::LocalPositionWriter>(
        [&dao](const auto& checkpoint) { return dao.checkpoint_position(checkpoint); });
    if(!(solo_persist ? save_solo(logger, *arrival, writer, solo_disconnect, solo_periodic) : replay_arrival(logger, *arrival, writer))) {
        return 1;
    }
    writer->close();
    const auto row = dao.character(arrival->id);
    const ember::dal::CharacterPosition expected = solo_persist ?
        ember::dal::CharacterPosition{solo_saved.x,solo_saved.y,solo_saved.z,solo_saved.orientation} :
        ember::dal::CharacterPosition{15.5f, -30.25f, 56.75f, 2.f};
    if(!row || ember::dal::CharacterPosition{row->position.x,row->position.y,row->position.z,row->orientation} != expected ||
       row->account_id != arrival->character.account_id || row->realm_id != arrival->character.realm_id ||
       row->map != arrival->character.map || row->level != arrival->level || row->name != arrival->character.name ||
       row->zone != arrival->character.zone || row->flags != arrival->character.flags) {
        return 1;
    }
    // The actual committed database row must invalidate an earlier roster
    // snapshot even after a replacement acquired the map lease. A new
    // entry using the committed row confirms the exact persisted spawn.
    {
        using ember::realm::world_enter::LocalPlayerEntry;
        const std::array maps{arrival->map_id};
        ember::map::PlayerState players(maps);
        auto mailbox = std::make_shared<ember::map::PlayerHandoff>();
        {
            LocalPlayerEntry stale(mailbox, arrival->character);
            ember::map::tick_players(players, *mailbox);
            if(stale.poll() != LocalPlayerEntry::Poll::ready || stale.confirms_roster(*row)) {
                return 1;
            }
        }
        ember::map::tick_players(players, *mailbox);
        LocalPlayerEntry fresh(mailbox, *row);
        ember::map::tick_players(players, *mailbox);
        if(fresh.poll() != LocalPlayerEntry::Poll::ready || !fresh.confirms_roster(*row)) {
            return 1;
        }
        std::cout << "PASS: real committed database row rejects stale roster admission and confirms fresh spawn. No client.\n";
    }
    ember::dal::PositionCheckpoint rejected{arrival->id, arrival->character.account_id,
        arrival->character.realm_id, arrival->character.map, expected, {20,21,22,0}};
    auto wrong = rejected;
    wrong.account_id++;
    if(dao.checkpoint_position(wrong)) { return 1; }
    wrong = rejected; wrong.realm_id++;
    if(dao.checkpoint_position(wrong)) { return 1; }
    wrong = rejected; wrong.map_id++;
    if(dao.checkpoint_position(wrong)) { return 1; }
    wrong = rejected; wrong.before = {arrival->position.x,arrival->position.y,arrival->position.z,arrival->position.orientation};
    if(dao.checkpoint_position(wrong)) { return 1; }
    wrong = rejected; wrong.after.x = std::numeric_limits<float>::infinity();
    if(dao.checkpoint_position(wrong)) { return 1; }
    std::cout << "PASS: scoped checkpoint rejected wrong account, realm, map, stale position and non-finite input.\n";
    return 0;
} catch(const std::exception& e) {
	std::cerr << "Character-list probe failed: " << e.what() << '\n';
	return 1;
}
