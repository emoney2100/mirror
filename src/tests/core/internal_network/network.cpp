// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/sockets/eventfd.h"
#include "core/hle/service/sockets/sockets_translate.h"
#include "core/internal_network/network.h"
#include "core/internal_network/sockets.h"

TEST_CASE("Network::Errors", "[core]") {
    Network::NetworkInstance network_instance; // initialize network

    Network::Socket socks[2];
    for (Network::Socket& sock : socks) {
        REQUIRE(sock.Initialize(Network::Domain::INET, Network::Type::STREAM,
                                Network::Protocol::TCP) == Network::Errno::SUCCESS);
    }

    Network::SockAddrIn addr{
        Network::Domain::INET,
        {127, 0, 0, 1},
        1, // hopefully nobody running this test has something listening on port 1
    };
    REQUIRE(socks[0].Connect(addr) == Network::Errno::CONNREFUSED);

    std::vector<u8> message{1, 2, 3, 4};
    REQUIRE(socks[1].Recv(0, message).second == Network::Errno::NOTCONN);
}

TEST_CASE("Network::DestAddrRequired", "[core]") {
    Network::NetworkInstance network_instance;

    // send() on an unconnected datagram socket fails with EDESTADDRREQ.
    Network::Socket sock;
    REQUIRE(sock.Initialize(Network::Domain::INET, Network::Type::DGRAM,
                            Network::Protocol::UDP) == Network::Errno::SUCCESS);
    const std::vector<u8> message{1, 2, 3, 4, 5, 6, 7, 8};
    const auto [ret, err] = sock.Send(message, 0);
    REQUIRE(ret == -1);
    REQUIRE(err == Network::Errno::DESTADDRREQ);

    const auto [guest_ret, guest_err] = Service::Sockets::Translate(std::make_pair(ret, err));
    REQUIRE(guest_ret == -1);
    REQUIRE(static_cast<u32>(guest_err) == 89);
}

TEST_CASE("Sockets::TranslateFailures", "[core]") {
    using Service::Sockets::Errno;
    using Service::Sockets::Translate;

    REQUIRE(Translate(Network::Errno::SUCCESS) == Errno::SUCCESS);
    for (int v = static_cast<int>(Network::Errno::BADF);
         v <= static_cast<int>(Network::Errno::OTHER); ++v) {
        REQUIRE(Translate(static_cast<Network::Errno>(v)) != Errno::SUCCESS);
    }
    REQUIRE(Translate(Network::Errno::MSGSIZE) == Errno::MSGSIZE);
    REQUIRE(Translate(Network::Errno::OTHER) == Errno::IO);
}

TEST_CASE("Sockets::EventFd", "[core]") {
    using Service::Sockets::BsdEventFd;
    using Service::Sockets::Errno;
    Network::NetworkInstance network_instance;

    const auto to_bytes = [](u64 value) {
        std::vector<u8> bytes(sizeof(value));
        std::memcpy(bytes.data(), &value, sizeof(value));
        return bytes;
    };
    const auto readable = [](BsdEventFd& eventfd) {
        std::vector<Network::PollFD> fds{
            {eventfd.GetPollSocket(), Network::PollEvents::In, Network::PollEvents{}}};
        Network::Poll(fds, 0);
        return True(fds[0].revents & Network::PollEvents::In);
    };

    auto [eventfd, err] = BsdEventFd::Create(0, 0);
    REQUIRE(err == Errno::SUCCESS);
    std::vector<u8> out(sizeof(u64));
    REQUIRE(eventfd->Read(out, true).second == Errno::AGAIN);
    REQUIRE(!readable(*eventfd));

    REQUIRE(eventfd->Write(to_bytes(3)).first == 8);
    REQUIRE(eventfd->Write(to_bytes(4)).first == 8);
    REQUIRE(readable(*eventfd));
    REQUIRE(eventfd->Read(out, true).first == 8);
    u64 value{};
    std::memcpy(&value, out.data(), sizeof(value));
    REQUIRE(value == 7);
    REQUIRE(!readable(*eventfd));

    auto [semaphore, sem_err] = BsdEventFd::Create(2, BsdEventFd::FLAG_SEMAPHORE);
    REQUIRE(sem_err == Errno::SUCCESS);
    REQUIRE(semaphore->Read(out, true).first == 8);
    REQUIRE(semaphore->Read(out, true).first == 8);
    REQUIRE(semaphore->Read(out, true).second == Errno::AGAIN);
}
