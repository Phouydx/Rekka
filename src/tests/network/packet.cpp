// SPDX-FileCopyrightText: Copyright 2026 Eden-RL Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <enet/enet.h>

#include "common/scope_exit.h"
#include "common/zstd_compression.h"
#include "network/packet.h"
#include "network/room.h"
#include "network/verify_user.h"

TEST_CASE("Packet: A list cannot be longer than its packet", "[network]") {
    Network::Packet packet;
    packet.Write(u32{0xFFFFFFFF});
    packet.Write(u8{1});
    std::vector<std::string> list;
    packet.Read(list);
    CHECK(list.empty());
    CHECK_FALSE(packet);
}

TEST_CASE("Packet: A list comes back as it was", "[network]") {
    const std::vector<std::string> names{"one", "", "three"};
    Network::Packet packet;
    packet.Write(names);
    packet.Write(std::vector<u8>{});
    std::vector<std::string> list;
    std::vector<u8> empty{1};
    packet.Read(list);
    packet.Read(empty);
    CHECK(list == names);
    CHECK(empty.empty());
    CHECK(packet);
}

TEST_CASE("Compression: Damaged data gives nothing", "[common]") {
    const std::vector<u8> data(1000, 7);
    auto packed = Common::Compression::CompressDataZSTDDefault(data.data(), data.size());
    CHECK(Common::Compression::DecompressDataZSTD(packed) == data);
    packed[0] ^= 0xFF;
    CHECK(Common::Compression::DecompressDataZSTD(packed).empty());
    CHECK(Common::Compression::DecompressDataZSTD({}).empty());
}

TEST_CASE("Room: An empty packet from outside does not end the room", "[network]") {
    REQUIRE(enet_initialize() == 0);
    SCOPE_EXIT {
        enet_deinitialize();
    };
    constexpr u16 port = 24931;
    Network::Room room;
    REQUIRE(room.Create("test", "", "127.0.0.1", port, "", 4, "", {}, nullptr, {}));

    ENetHost* const client = enet_host_create(nullptr, 1, 1, 0, 0);
    REQUIRE(client != nullptr);
    ENetAddress address{};
    enet_address_set_host(&address, "127.0.0.1");
    address.port = port;
    ENetPeer* const peer = enet_host_connect(client, &address, 1, 0);
    ENetEvent event{};
    REQUIRE(enet_host_service(client, &event, 3000) > 0);
    REQUIRE(event.type == ENET_EVENT_TYPE_CONNECT);

    enet_peer_send(peer, 0, enet_packet_create(nullptr, 0, ENET_PACKET_FLAG_RELIABLE));
    // A question that the room answers shows that it got past the empty packet
    const u8 ask = Network::IdModGetBanList;
    enet_peer_send(peer, 0, enet_packet_create(&ask, 1, ENET_PACKET_FLAG_RELIABLE));
    REQUIRE(enet_host_service(client, &event, 3000) > 0);
    REQUIRE(event.type == ENET_EVENT_TYPE_RECEIVE);
    CHECK(event.packet->data[0] == Network::IdModPermissionDenied);
    enet_packet_destroy(event.packet);

    enet_peer_reset(peer);
    enet_host_destroy(client);
    room.Destroy();
}
