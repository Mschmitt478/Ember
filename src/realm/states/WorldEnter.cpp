/*
 * Copyright (c) 2020 - 2026 Ember
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "WorldEnter.h"
#include "LocalMovement.h"
#include "LocalInitialState.h"
#include "../ClientContext.h"
#include "../ClientHandler.h"
#include "../ClientConnection.h"
#include "../ConnectionCork.h"
#include "../RealmQueue.h"
#include "../CharacterClient.h"
#include "../ConfigStore.h"
#include "../EventDispatcher.h"
#include "../Events.h"
#include <commands/Utility.h>
#include <logger/CommandSink.h>
#include <protocol/Deserialise.h>
#include <protocol/server/TriggerCinematic.h>
#include <protocol/server/LoginVerifyWorld.h>
#include <protocol/server/TutorialFlags.h>
#include <protocol/server/LoginSettimespeed.h>
#include <protocol/server/AccountDataTimes.h>
#include <protocol/server/UpdateObject.h>
#include <protocol/server/MessageChat.h>
#include <protocol/client/MessageChat.h>
#include <protocol/server/NameQueryResponse.h>
#include <protocol/client/NameQuery.h>
#include <protocol/client/RequestRaidInfo.h>
#include <protocol/server/RaidInstanceInfo.h>
#include <protocol/client/QueryTime.h>
#include <protocol/client/SetActiveMover.h>
#include <protocol/server/QueryTimeResponse.h>
#include <protocol/server/QueryNextMailTime.h>
#include <protocol/client/QueryNextMailTime.h>
#include <protocol/client/ZoneUpdate.h>
#include <protocol/client/MoveSetFacing.h>
#include <protocol/client/MoveStartForward.h>
#include <protocol/client/MoveStartBackward.h>
#include <protocol/client/MoveStop.h>
#include <protocol/client/MoveStartStrafeLeft.h>
#include <protocol/client/MoveStartStrafeRight.h>
#include <protocol/client/MoveStopStrafe.h>
#include <protocol/client/MoveStartTurnLeft.h>
#include <protocol/client/MoveStartTurnRight.h>
#include <protocol/client/MoveStopTurn.h>
#include <protocol/client/MoveHeartbeat.h>
#include <protocol/client/MoveJump.h>
#include <protocol/client/MoveSetRunMode.h>
#include <protocol/client/MoveSetWalkMode.h>
#include <protocol/client/MoveSetPitch.h>
#include <protocol/client/MoveStartPitchUp.h>
#include <protocol/client/MoveStartPitchDown.h>
#include <protocol/client/MoveStopPitch.h>
#include <protocol/client/MoveStartSwim.h>
#include <protocol/client/MoveStopSwim.h>
#include <protocol/server/LogoutResponse.h>
#include <protocol/server/LogoutComplete.h>
#include <protocol/client/LogoutRequest.h>
#include <protocol/client/PlayerLogout.h>
#include <protocol/client/MoveSetRawPosition.h>
#include <protocol/server/CharacterLoginFailed.h>
#include <protocol/client/ItemQuerySingle.h>
#include <protocol/server/ItemQuerySingleResponse.h>
#include <protocol/client/GMTicketGetTicket.h>
#include <protocol/server/GMTicketGetTicket.h>
#include <protocol/server/BattlefieldStatus.h>
#include <protocol/server/MeetingstoneSetqueue.h>
#include <protocol/client/TutorialFlag.h>
#include <protocol/server/TutorialFlags.h>
#include <protocol/server/ChannelNotify.h>
#include <protocol/server/Notification.h>
#include <protocol/client/MeetingStoneInfo.h>
#include <protocol/client/MoveFallLand.h>
#include <protocol/client/MoveTimeSkipped.h>
#include <protocol/client/Standstatechange.h>
#include <protocol/client/WorldTeleport.h>
#include <protocol/server/NewWorld.h>
#include <protocol/client/JoinChannel.h>
#include <protocol/client/UpdateAccountData.h>
#include <protocol/client/BattlefieldStatus.h>
#include <chrono>
#include <format>
#include <span>
#include <ctime>

/*
 * This entire file is just temporary test code 
 */

namespace ember::realm::world_enter {

std::uint32_t get_time() {
	// bbrrrr, it'll do for now
	auto now = std::chrono::system_clock::now();
	auto now_time_t = std::chrono::system_clock::to_time_t(now);
	std::tm tm_now;

#if _MSC_VER && !__INTEL_COMPILER
	localtime_s(&tm_now, &now_time_t);
#else
	localtime_r(&now_time_t, &tm_now);
#endif

	int year = (tm_now.tm_year + 1900 - 2000) << 24;
	int month = tm_now.tm_mon << 20;  
	int day = (tm_now.tm_mday - 1) << 14;
	int dow = tm_now.tm_wday << 11;
	int hour = tm_now.tm_hour << 6;

	return tm_now.tm_min + hour + dow + day + month + year;
}

void send_initial_world(ClientContext& ctx, const protocol::server::PlayerSpawn& spawn, bool local, std::uint32_t zone = 0) {
	ConnectionCork cork(ctx.connection()); // just a basic mechanism test

	if(local) {
		if(!emit_local_initial_state(spawn, zone, get_time(), [&](auto& packet) { ctx.send(packet); })) {
			return;
		}
	} else {
		protocol::smsg_trigger_cinematic cinematic;
		cinematic->sequence_id = 84; // legacy demonstration
		ctx.send(cinematic);

		protocol::smsg_login_verify_world verify_world;
		if(!protocol::server::populate_login_verify(verify_world.payload, spawn)) {
			return;
		}
		ctx.send(verify_world);

		protocol::smsg_tutorial_flags tutorial_flags;
		ctx.send(tutorial_flags);

		protocol::smsg_create_player_object update_object;
		update_object->player = spawn;
		ctx.send(update_object);

		protocol::smsg_login_settimespeed time_speed;
		time_speed->speed = 0.01666667f;
		time_speed->time = get_time();
		ctx.send(time_speed);

		protocol::smsg_account_data_times adt;
		ctx.send(adt);
	}

	/*protocol::smsg_weather weather;
	weather->change = weather->INSTANT;
	weather->grade = 1.f;
	weather->type = weather->RAIN;
	weather->sound_id = 8535;
	ctx.send(weather);*/

	protocol::smsg_messagechat motd;
	motd->language = 0;
	motd->type = protocol::ChatType::system;
	motd->message = local ? "Welcome to Ember solo research." : "Welcome to a hacked together Ember test.";
	motd->player_guid = 0;
	motd->player_tag = protocol::PlayerChatTag::tag_none;
	ctx.send(motd);
}

// Only the opt-in local profile follows this path. The account and realm
// are taken from the existing client session, not supplied by the packet.
void local_entry_failed(ClientContext& ctx) {
	auto& state = std::get<Context>(ctx.state_ctx);
	state.local_entry.reset();
	protocol::smsg_character_login_failed response;
	response->result = protocol::Result::char_login_no_world;
	ctx.send(response);
	ctx.state_update(ClientState::cs_character_list);
}

// Distinct attempt IDs prevent a late first roster response from being
// mistaken for the fresh read taken after acquiring map ownership.
void request_local_roster(ClientContext& ctx, Context& state) {
	state.attempt = ++ctx.local_login_attempt;
	const auto ident = ctx.handler().ident();
	const auto attempt = state.attempt;
	const auto& dispatcher = ctx.dispatcher;
	ctx.character_rpc.retrieve_characters(ctx.account->id,
		[dispatcher, ident, attempt](auto status, auto characters) {
			dispatcher.post(ident, PlayerLoginRoster(attempt, status, std::move(characters)));
		});
}

void initiate_player_login(ClientContext& ctx, const PlayerLogin& event) {
	auto& state = std::get<Context>(ctx.state_ctx);
	if(!ctx.local_world) {
		state.character_id = event.character_id_;
		send_initial_world(ctx, protocol::server::prototype_player, false);
		return;
	}
	if(state.state != State::initiated) {
		return;
	}
	if(!ctx.account || !event.character_id_ || !ctx.local_world->acquire()) {
		local_entry_failed(ctx);
		return;
	}
	state.character_id = event.character_id_;
	state.state = State::waiting_roster;
	state.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	request_local_roster(ctx, state);
	ctx.start_timer(std::chrono::milliseconds(50));
}

void local_roster_ready(ClientContext& ctx, const PlayerLoginRoster& result) {
	auto& state = std::get<Context>(ctx.state_ctx);
	if(!ctx.local_world || (state.state != State::waiting_roster && state.state != State::validating_roster) ||
	   state.attempt != result.attempt) {
		return;
	}
	if(!ctx.account || result.status != rpc::Character::Status::ok ||
	   std::chrono::steady_clock::now() >= state.deadline) {
		local_entry_failed(ctx);
		return;
	}
	const auto realm_id = ctx.cfg_store.config().realm.id;
	auto selected = select_local_character(result.characters, state.character_id, ctx.account->id, realm_id);
	auto mailbox = ctx.local_world->acquire();
	if(!selected || !mailbox) {
		local_entry_failed(ctx);
		return;
	}
	if(state.state == State::validating_roster) {
		if(!state.local_entry || !state.local_entry->bound_to(mailbox) ||
		   !state.local_entry->confirms_roster(*selected)) {
			LOG_WARN(ctx.logger, "Local roster changed during map admission for character {}; retry entry", state.character_id);
			local_entry_failed(ctx);
			return;
		}
		ctx.cancel_timer();
		state.state = State::entered;
		send_initial_world(ctx, state.local_entry->spawn(), true, state.local_entry->character().zone);
		LOG_INFO(ctx.logger, "Local world entry acknowledged for character {} (roster revalidated)", state.character_id);
		return;
	}
	state.local_entry.emplace(std::move(mailbox), std::move(*selected));
	state.state = State::waiting_world;
}

void poll_local_motion(ClientContext& ctx) {
	auto& state = std::get<Context>(ctx.state_ctx);
	if(!state.local_entry || !state.local_entry->bound_to(ctx.local_world->acquire())) {
		ctx.state_update(ClientState::cs_session_closed);
		return;
	}
	using Motion = LocalPlayerEntry::Motion;
	const auto motion = state.local_entry->poll_movement();
	if(motion == Motion::failed) {
		ctx.state_update(ClientState::cs_session_closed);
		return;
	}
	if(state.local_entry->accepted_moves() && !state.movement_logged) {
		const auto position = state.local_entry->acknowledged_position();
		LOG_INFO(ctx.logger, "Local map acknowledged movement for character {} to ({}, {}, {})",
		         state.character_id, position.x, position.y, position.z);
		state.movement_logged = true;
	}
	using Checkpoint = LocalPlayerEntry::Checkpoint;
	const auto checkpoint = state.local_entry->poll_checkpoint(ctx.local_world->acquire_writer());
	if(checkpoint == Checkpoint::failed) {
		LOG_ERROR(ctx.logger, "Local periodic position checkpoint failed for character {}", state.character_id);
		ctx.state_update(ClientState::cs_session_closed);
		return;
	}
	if(checkpoint == Checkpoint::saved) {
		LOG_DEBUG(ctx.logger, "Local periodic position checkpoint committed for character {}", state.character_id);
	}
	if((motion == Motion::pending || checkpoint == Checkpoint::pending) && !state.movement_timer) {
		state.movement_timer = true;
		state.checkpoint_timer = false;
		ctx.start_timer(std::chrono::milliseconds(50));
	} else if(state.local_entry->checkpoint_pending_or_dirty() && !state.movement_timer && !state.checkpoint_timer) {
		// An idle but dirty character still saves when the interval expires.
		state.checkpoint_timer = true;
		ctx.start_timer(std::chrono::seconds(1));
	}
}

template<protocol::is_packet Packet>
void handle_local_motion(ClientContext& ctx) {
	auto decoded = decode_local_movement<Packet>(ctx.stream());
	if(!decoded) {
		return ctx.stream_err(decoded.error());
	}
	auto& state = std::get<Context>(ctx.state_ctx);
	if(!*decoded || !state.active_mover || !state.local_entry ||
	   !state.local_entry->queue_position(**decoded)) {
		return;
	}
	poll_local_motion(ctx);
}

void poll_local_logout(ClientContext& ctx) {
	auto& state = std::get<Context>(ctx.state_ctx);
	if(!state.local_entry || !state.local_entry->bound_to(ctx.local_world->acquire())) {
		ctx.state_update(ClientState::cs_session_closed);
		return;
	}
	using Logout = LocalPlayerEntry::Logout;
	switch(state.local_entry->poll_logout(ctx.local_world->acquire_writer())) {
		case Logout::pending:
			ctx.start_timer(std::chrono::milliseconds(50));
			return;
		case Logout::failed:
			LOG_ERROR(ctx.logger, "Local position checkpoint failed for character {}", state.character_id);
			ctx.state_update(ClientState::cs_session_closed);
			return;
		case Logout::saved:
			break;
	}
	const auto position = state.local_entry->acknowledged_position();
	LOG_INFO(ctx.logger, "Local logout checkpoint complete for character {} at ({}, {}, {})",
	         state.character_id, position.x, position.y, position.z);
	ConnectionCork cork(ctx.connection());
	protocol::smsg_logout_response response;
	response->result = protocol::LogoutResult::success;
	response->speed = protocol::LogoutSpeed::instant;
	ctx.send(response);
	protocol::smsg_logout_complete complete;
	ctx.send(complete);
	ctx.state_update(ClientState::cs_character_list);
}

void poll_local_entry(ClientContext& ctx) {
	auto& state = std::get<Context>(ctx.state_ctx);
	if(ctx.local_world && state.state == State::saving_position) {
		poll_local_logout(ctx);
		return;
	}
	if(ctx.local_world && state.state == State::entered) {
		state.movement_timer = false;
		state.checkpoint_timer = false;
		poll_local_motion(ctx);
		return;
	}
	if(!ctx.local_world || (state.state != State::waiting_roster && state.state != State::waiting_world &&
	                       state.state != State::validating_roster)) {
		return;
	}
	if(std::chrono::steady_clock::now() >= state.deadline) {
		local_entry_failed(ctx);
		return;
	}
	if(state.local_entry) {
		if(!state.local_entry->bound_to(ctx.local_world->acquire())) {
			local_entry_failed(ctx);
			return;
		}
		if(state.state == State::validating_roster) {
			ctx.start_timer(std::chrono::milliseconds(50));
			return;
		}
		using Poll = LocalPlayerEntry::Poll;
		switch(state.local_entry->poll()) {
			case Poll::failed:
				local_entry_failed(ctx);
				return;
			case Poll::ready:
				if(!ctx.account) {
					local_entry_failed(ctx);
					return;
				}
				// The map lease now excludes previous writers. Re-read the
				// roster inside the original attempt deadline before spawning.
				state.state = State::validating_roster;
				request_local_roster(ctx, state);
				ctx.start_timer(std::chrono::milliseconds(50));
				return;
			case Poll::pending:
				break;
		}
	}
	ctx.start_timer(std::chrono::milliseconds(50));
}

void enter(ClientContext& ctx) {
	ctx.state_ctx = Context{};
}

void handle_name_query(ClientContext& ctx) {
	message_view<protocol::cmsg_name_query> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_name_query_response response{};
	if(ctx.local_world) {
		const auto& state = std::get<Context>(ctx.state_ctx);
		if(!state.local_entry || packet->guid != state.character_id) {
			return;
		}
		const auto& character = state.local_entry->character();
		response->name = character.name;
		response->race = character.race;
		response->gender = character.gender;
		response->class_ = character.class_;
	} else {
		response->name = "Chaosvex";
	}
	response->guid = packet->guid;
	ctx.send(response);
}

void handle_active_mover(ClientContext& ctx) {
	message_view<protocol::cmsg_set_active_mover> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
	if(ctx.local_world) {
		auto& state = std::get<Context>(ctx.state_ctx);
		state.active_mover = packet->guid == state.character_id;
	}

}

void handle_query_time(ClientContext& ctx) {
	protocol::cmsg_query_time packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_query_time_response response;
	response->time = get_time();
	ctx.send(response);
}

void handle_request_raid_info(ClientContext& ctx) {
	protocol::cmsg_request_raid_info packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_raid_instance_info response;
	ctx.send(response);
}

void handle_item_query(ClientContext& ctx) {
	message_view<protocol::cmsg_item_query_single> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_item_query_single_response response;
	response->item = packet->item;
	ctx.send(response);
}

void handle_mail_query(ClientContext& ctx) {
	protocol::msg_query_next_mail_time_c packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::msg_query_next_mail_time_s response;
	response->next_time = -1.f;
	ctx.send(response);
}

void handle_gmticket_getticket(ClientContext& ctx) {
	protocol::msg_query_next_mail_time_c packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_gmticket_getticket response;
	response->status = protocol::GMTicketStatus::default_status;
	ctx.send(response);
}

void handle_battlefield_status(ClientContext& ctx) {
	protocol::cmsg_battlefield_status packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_battlefield_status response;
	response->map = 0;
	response->position = 0;
	ctx.send(response);
}

void handle_meetingstone_info(ClientContext& ctx) {
	message_view<protocol::cmsg_meetingstone_info> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_meetingstone_setqueue response;
	response->area = 0;
	response->status = protocol::MeetingStoneStatus::none;
	ctx.send(response);
}

std::uint64_t packed_guid = 0;

void handle_move_time_skipped(ClientContext& ctx) {
	message_view<protocol::cmsg_move_time_skipped> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	// squirrel this away :)
	packed_guid = packet->guid;
}

void handle_move_fall_land(ClientContext& ctx) {
	protocol::msg_move_fall_land_c packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
}

void handle_move_set_facing(ClientContext& ctx) {
	protocol::msg_move_set_facing_c packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
}

void handle_zone_update(ClientContext& ctx) {
	message_view<protocol::cmsg_zoneupdate> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
}

void handle_update_account_data(ClientContext& ctx) {
	message_view<protocol::cmsg_update_account_data> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
}

void handle_join_channel(ClientContext& ctx) {
	message_view<protocol::cmsg_join_channel> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	protocol::smsg_channel_notify response;
	response->notify_type = protocol::ChatNotify::you_joined_notice;
	response->channel_name = packet->name;
	response->unused = 0;
	response->channel_instance = 0;
	ctx.send(response);

	LOG_DEBUG(ctx.logger, "{}", response->channel_name);
}

void handle_tutorial_flag(ClientContext& ctx) {
	protocol::cmsg_tutorial_flag packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
}

// again, this entire file is just for testing other dev functionality
std::shared_ptr<log::CommandSink> cmdsink;

void patch_console_test(ClientContext& ctx) {
	const auto sinks = ctx.logger.fetch_sinks(log::CommandSink::type());

	if(sinks.empty()) {
		return;
	}

	cmdsink = dynamic_pointer_cast<log::CommandSink>(sinks.front());
}

// also temporary, if it's not clear - this needs to be properly hooked
// up to the actual command system at some point in the future, but not right now
bool handle_command(ClientContext& ctx, std::string_view message) try {
	message.remove_prefix(1); // remove the leading dot
	auto tokens = commands::parse_input(message);
	std::span token_span(tokens);

	if(tokens.empty()) {
		return false;
	}

#ifdef _WIN32
	if(token_span.front() == "console_stop") {
		cmdsink.reset();
		return true;
	}

	if(token_span.front() == "console") {
		if(!cmdsink) {
			patch_console_test(ctx);
		}

		if(!cmdsink) {
			return false;
		}

		// trim message
		if(!message.starts_with("console ")) {
			return false;
		}

		message = message.substr(8, -1);
		cmdsink->invoke(message);
		return true;
	}
#endif

	if(token_span.front() == "log") {
		token_span = token_span.subspan(1, -1);
		
		if(token_span.empty()) {
			return false;
		}

		if(token_span.front() == "stop") {
			ctx.handler().log_redirect_stop();
			return true;
		}

		const auto severity = log::severity_string(token_span.front());

		token_span = token_span.subspan(1, -1);

		if(token_span.empty()) {
			return false;
		}

		auto type = LogRedirect::Type::message;

		if(token_span.front() == "console") {
			type = LogRedirect::Type::console;
		} else if(token_span.front() == "chat") {
			type = LogRedirect::Type::message;
		} else {
			return false;
		}

		if(!ctx.packet_logging()) {
			ctx.handler().log_redirect(type, severity);
		} else {
			protocol::smsg_notification resp;
			resp->notification = "Disable packet logging for yourself first - "
			                     "this would wipe out time, forwards and backwards";
			ctx.send(resp);
			return false;
		}

		return true;
	}

	return false;
} catch(std::exception& e) {
	return false;
}

void handle_messagechat(ClientContext& ctx) {
	protocol::cmsg_messagechat packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	LOG_DEBUG(ctx.logger, "{}: {}", packet->channel, packet->message);

	if(packet->message.starts_with(".")) {
		if(!handle_command(ctx, packet->message)) {
			protocol::smsg_notification resp;
			resp->notification = "Could not execute command";
			ctx.send(resp);
		}

		return;
	}

	protocol::smsg_messagechat response;
	response->type = packet->type;
	response->message = packet->message;
	response->language = 0; // universal, we don't have any learned skills in this test
	response->player_guid = packed_guid;
	response->player_tag = protocol::PlayerChatTag::tag_gm;
	
	if(packet->type == protocol::ChatType::channel) {
		response->channel_name = packet->channel;
		response->player_rank = 14;
	} else {
		response->player_guid = packed_guid;
		response->chat_name_attr = packed_guid;
		response->speech_bubble_attr = packed_guid;
	}

	ctx.send(response);
}

template<protocol::is_packet Packet>
void handle_local_logout(ClientContext& ctx) {
	Packet packet;
	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
	auto& state = std::get<Context>(ctx.state_ctx);
	if(!state.local_entry) {
		ctx.state_update(ClientState::cs_session_closed);
		return;
	}
	state.state = State::saving_position;
	state.local_entry->begin_logout();
	poll_local_logout(ctx);
}

void handle_logout_request(ClientContext& ctx) {
	protocol::smsg_character_login_failed response;
	response->result= protocol::Result::char_login_no_world;
	ctx.send(response);
	ctx.state_update(ClientState::cs_character_list);
}

void handle_standstate_change(ClientContext& ctx) {
	message_view<protocol::cmsg_standstatechange> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}
}

void handle_world_teleport(ClientContext& ctx) {
	message_view<protocol::cmsg_world_teleport> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	LOG_DEBUG(ctx.logger, "Worldport, map: {}, x: {}, y: {}, z: {}, o: {}",
	          packet->map, packet->position.x, packet->position.y, packet->position.z, packet->orientation);

	protocol::smsg_new_world response;
	response->map = packet->map;
	response->position.x = packet->position.x;
	response->position.y = packet->position.y;
	response->position.z = packet->position.z;
	response->orientation = packet->orientation;
	ctx.send(response);

	protocol::smsg_update_object update_object;
	ctx.send(update_object);

}

void handle_move_set_raw_position(ClientContext& ctx) {
	message_view<protocol::cmsg_move_set_raw_position> packet;

	if(auto result = protocol::deserialise(packet, ctx.stream()); !result) {
		return ctx.stream_err(result);
	}

	//protocol::msg_move_set_raw_position_ack response;
	//ctx.send(response);
}

// everything in this file is for testing only
void handle_packet(ClientContext& ctx, protocol::ClientOpcode opcode) {
	using enum protocol::ClientOpcode;

	if(ctx.local_world) {
		const auto& state = std::get<Context>(ctx.state_ctx);
		if(state.state != State::entered) {
			return; // no ordinary game packets until map acknowledgment
		}
		switch(opcode) {
			case msg_move_start_forward: return handle_local_motion<protocol::msg_move_start_forward_c>(ctx);
			case msg_move_start_backward: return handle_local_motion<protocol::msg_move_start_backward_c>(ctx);
			case msg_move_stop: return handle_local_motion<protocol::msg_move_stop_c>(ctx);
			case msg_move_start_strafe_left: return handle_local_motion<protocol::msg_move_start_strafe_left_c>(ctx);
			case msg_move_start_strafe_right: return handle_local_motion<protocol::msg_move_start_strafe_right_c>(ctx);
			case msg_move_stop_strafe: return handle_local_motion<protocol::msg_move_stop_strafe_c>(ctx);
			case msg_move_start_turn_left: return handle_local_motion<protocol::msg_move_start_turn_left_c>(ctx);
			case msg_move_start_turn_right: return handle_local_motion<protocol::msg_move_start_turn_right_c>(ctx);
			case msg_move_stop_turn: return handle_local_motion<protocol::msg_move_stop_turn_c>(ctx);
			case msg_move_heartbeat: return handle_local_motion<protocol::msg_move_heartbeat_c>(ctx);
			case msg_move_jump: return handle_local_motion<protocol::msg_move_jump_c>(ctx);
			case msg_move_fall_land: return handle_local_motion<protocol::msg_move_fall_land_c>(ctx);
			case msg_move_set_facing: return handle_local_motion<protocol::msg_move_set_facing_c>(ctx);
			case msg_move_set_run_mode: return handle_local_motion<protocol::msg_move_set_run_mode_c>(ctx);
			case msg_move_set_walk_mode: return handle_local_motion<protocol::msg_move_set_walk_mode_c>(ctx);
			case msg_move_set_pitch: return handle_local_motion<protocol::msg_move_set_pitch_c>(ctx);
			case msg_move_start_pitch_up: return handle_local_motion<protocol::msg_move_start_pitch_up_c>(ctx);
			case msg_move_start_pitch_down: return handle_local_motion<protocol::msg_move_start_pitch_down_c>(ctx);
			case msg_move_stop_pitch: return handle_local_motion<protocol::msg_move_stop_pitch_c>(ctx);
			case msg_move_start_swim: return handle_local_motion<protocol::msg_move_start_swim_c>(ctx);
			case msg_move_stop_swim: return handle_local_motion<protocol::msg_move_stop_swim_c>(ctx);
			case cmsg_logout_request: return handle_local_logout<protocol::cmsg_logout_request>(ctx);
			case cmsg_player_logout: return handle_local_logout<protocol::cmsg_player_logout>(ctx);
			default: break;
		}
		// The legacy test console/chat/teleport are not part of solo entry.
		if(opcode == cmsg_messagechat || opcode == cmsg_world_teleport ||
		   opcode == cmsg_move_set_raw_position || opcode == cmsg_move_time_skipped) {
			return;
		}
	}

	switch(opcode) {
		case cmsg_name_query:
			handle_name_query(ctx);
			break;
		case cmsg_set_active_mover:
			handle_active_mover(ctx);
			break;
		case cmsg_query_time:
			handle_query_time(ctx);
			break;
		case cmsg_request_raid_info:
			handle_request_raid_info(ctx);
			break;
		case cmsg_item_query_single:
			handle_item_query(ctx);
			break;
		case msg_query_next_mail_time:
			handle_mail_query(ctx);
			break;
		case cmsg_gmticket_getticket:
			handle_gmticket_getticket(ctx);
			break;
		case cmsg_battlefield_status:
			handle_battlefield_status(ctx);
			break;
		case cmsg_meetingstone_info:
			handle_meetingstone_info(ctx);
			break;
		case cmsg_move_time_skipped:
			handle_move_time_skipped(ctx);
			break;
		case msg_move_fall_land:
			handle_move_fall_land(ctx);
			break;
		case cmsg_zoneupdate:
			handle_zone_update(ctx);
			break;
		case cmsg_update_account_data:
			handle_update_account_data(ctx);
			break;
		case cmsg_join_channel:
			handle_join_channel(ctx);
			break;
		case msg_move_set_facing:
			handle_move_set_facing(ctx);
			break;
		case cmsg_tutorial_flag:
			handle_tutorial_flag(ctx);
			break;
		case cmsg_messagechat:
			handle_messagechat(ctx);
			break;
		case cmsg_logout_request:
			handle_logout_request(ctx);
			break;
		case cmsg_standstatechange:
			handle_standstate_change(ctx);
			break;
		case cmsg_world_teleport:
			handle_world_teleport(ctx);
			break;
		case cmsg_move_set_raw_position:
			handle_move_set_raw_position(ctx);
			break;
		default:
			break;
	}
}

void system_notification(ClientContext& ctx, std::string_view message) {
	protocol::smsg_notification packet;
	packet->notification = message;
	ctx.send(packet);
}

void log_msg(ClientContext& ctx, const LogRedirect& event) {
	if(event.type == LogRedirect::Type::console) {
		system_notification(ctx, event.message);
		return;
	}

	protocol::smsg_messagechat msg;
	msg->language = 0;
	msg->type = protocol::ChatType::system;
	msg->message = event.message;
	msg->player_guid = 0;
	msg->player_tag = protocol::PlayerChatTag::tag_none;
	ctx.send(msg);
}

void system_msg(ClientContext& ctx, const SystemMessage& event) {
	if(event.type == SystemMessage::Type::console) {
		system_notification(ctx, event.message);
		return;
	}

	protocol::smsg_messagechat msg;
	msg->language = 0;

	if(event.type == SystemMessage::Type::whisper) {
		msg->type = protocol::ChatType::monster_whisper;
		msg->channel_name = "System";
		msg->message = event.message;
	} else {
		msg->type = protocol::ChatType::system;
		msg->message = std::format("[SERVER] {}", event.message);
	}

	msg->player_guid = 0;
	msg->player_tag = protocol::PlayerChatTag::tag_none;
	ctx.send(msg);
}

void handle_event(ClientContext& ctx, const Event& event) {
	using enum EventType;

    switch(event.type) {
        case player_login:
            initiate_player_login(ctx, event.as<PlayerLogin>());
            break;
		case player_login_roster:
			local_roster_ready(ctx, event.as<PlayerLoginRoster>());
			break;
		case timer_expired:
			poll_local_entry(ctx);
			break;
		case system_message:
			if(!ctx.local_world || std::get<Context>(ctx.state_ctx).state == State::entered) {
				system_msg(ctx, event.as<SystemMessage>());
			}
			break;
		case log_redirect:
			if(!ctx.local_world) {
				log_msg(ctx, event.as<LogRedirect>());
			}
			break;
        default:
            break;
    }
}

void exit(ClientContext& ctx) {
	if(ctx.local_world) {
		ctx.cancel_timer();
		auto& state = std::get<Context>(ctx.state_ctx);
		if(state.local_entry && (state.state == State::entered || state.state == State::saving_position) &&
		   state.local_entry->bound_to(ctx.local_world->acquire())) {
			// Never block session teardown. The character writer owns the save
			// lease and logs backend failures; this only queues work.
			auto save = state.local_entry->checkpoint_on_disconnect(ctx.local_world->acquire_writer());
			if(save.valid() && save.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
			   save.get() != map::LocalPositionWriter::Result::saved) {
				LOG_ERROR(ctx.logger, "Local disconnect checkpoint refused for character {}", state.character_id);
			}
		}
		state.local_entry.reset();
	}
}

} // world_enter, realm, ember