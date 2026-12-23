/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#include <protocol/server/PlayerSpawn.h>
#include <bit>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {
using namespace ember::protocol::server;

struct Bytes {
    std::vector<std::uint8_t> bytes;
    template<class T> requires std::is_integral_v<T>
    Bytes& operator<<(T n) {
        for(unsigned i = 0; i < sizeof(T); ++i) {
            bytes.push_back(static_cast<std::uint8_t>(n >> (i * 8)));
        }
        return *this;
    }
    Bytes& operator<<(float value) { return *this << std::bit_cast<std::uint32_t>(value); }
    Bytes& operator<<(const ember::protocol::PackedGuid& guid) { return guid.operator<<(*this); }
};

struct WorldLocation {
    std::uint32_t map = 0;
    struct { float x, y, z; } position{};
    float orientation = 0;
};

void require(bool ok, std::string_view detail) {
    if(!ok) {
        std::cerr << "FAIL: " << detail << '\n';
        std::exit(EXIT_FAILURE);
    }
}

std::uint64_t read(const Bytes& b, std::size_t offset, std::size_t width) {
    std::uint64_t result = 0;
    require(offset + width <= b.bytes.size(), "field available");
    for(std::size_t i = 0; i < width; ++i) {
        result |= static_cast<std::uint64_t>(b.bytes[offset + i]) << (i * 8);
    }
    return result;
}

float f32(const Bytes& b, std::size_t offset) {
    return std::bit_cast<float>(static_cast<std::uint32_t>(read(b, offset, 4)));
}
}

int main() {
    // The original hard-coded Ember create block, preserved as golden bytes.
    constexpr std::array<std::uint8_t, 131> legacy{
        1,0,0,0,0,3,1,4,4,113,0,0,0,0,0,0,0,0,
        205,215,11,198,53,126,4,195,249,15,167,66,0,0,0,0,0,0,0,0,
        0,0,128,63,0,0,0,65,0,0,144,64,0,0,0,0,0,0,0,0,219,15,73,64,
        1,1,0,0,5,23,0,64,16,28,0,0,0,0,0,0,0,0,0,0,0,24,0,0,0,
        4,0,0,0,0,0,0,0,25,0,0,0,0,0,128,63,100,0,0,0,100,0,0,0,
        1,0,0,0,1,0,0,0,1,1,1,1,50,0,0,0,50,0,0,0
    };
    Bytes old;
    require(write_player_create(old, prototype_player), "legacy snapshot is valid");
    require(old.bytes.size() == legacy.size() &&
            std::equal(old.bytes.begin(), old.bytes.end(), legacy.begin()),
            "new encoder exactly reproduces all 131 original bytes");
    std::cout << "Legacy create block reproduced byte-for-byte (131 bytes).\n";

    PlayerSpawn p{9201, 4242, 12.5f,-34.25f,56.75f,1.25f,
                  73, 110, 7, 1, 1, 1, 0, 1, 49, 49};
    Bytes packet;
    WorldLocation location;
    require(write_player_create(packet, p) && populate_login_verify(location, p), "fixture encoded");
    require(packet.bytes.size() == 132 && packet.bytes[6] == 3 &&
            packet.bytes[7] == 0xf1 && packet.bytes[8] == 0x23, "two-byte packed GUID");
    require(read(packet, 0, 4) == 1 && read(packet, 88, 8) == p.guid,
            "object count and unpacked GUID agree");
    require(location.map == p.map && f32(packet, 19) == location.position.x &&
            f32(packet, 23) == location.position.y && f32(packet, 27) == location.position.z &&
            f32(packet, 31) == location.orientation, "both initial packets describe identical position");
    require(read(packet, 104, 4) == 73 && read(packet, 108, 4) == 110 &&
            read(packet, 112, 4) == 7 && read(packet, 116, 4) == 1 &&
            read(packet, 120, 4) == 0x01000101 && read(packet, 124, 4) == 49 &&
            read(packet, 128, 4) == 49, "typed appearance/health/level fields");
    std::cout << "Character 9201: packed and unpacked GUID match; verify and create position "
                 "(12.5, -34.25, 56.75), orientation 1.25, level 7.\n";

    p.guid = 0x0100000000000042ULL;
    Bytes sparse;
    require(write_player_create(sparse, p) && sparse.bytes[6] == 0x81 &&
            sparse.bytes[7] == 0x42 && sparse.bytes[8] == 1 && read(sparse, 88, 8) == p.guid,
            "sparse high-byte GUID encoded correctly");

    Bytes rejected;
    p.orientation = std::numeric_limits<float>::quiet_NaN();
    const auto previous = location;
    require(!write_player_create(rejected, p) && rejected.bytes.empty() &&
            !populate_login_verify(location, p) && location.orientation == previous.orientation,
            "invalid input changes neither output");
    p.orientation = 0.f;
    p.guid = 0;
    require(!write_player_create(rejected, p) && rejected.bytes.empty(), "zero identity refused");
    std::cout << "PASS: typed world verification/self-create payloads agree; invalid data refused. No client.\n";
}
