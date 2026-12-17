// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>
#include <limits>
#include <vector>

#include "common/logging.h"
#include "core/hle/service/sockets/eventfd.h"
#include "core/hle/service/sockets/sockets_translate.h"
#include "core/internal_network/network.h"
#include "core/internal_network/sockets.h"

import network;

namespace Service::Sockets {

namespace {
constexpr u64 MAX_COUNTER = (std::numeric_limits<u64>::max)() - 1;
}

BsdEventFd::BsdEventFd(std::unique_ptr<Network::Socket> signal_, bool semaphore_)
    : signal{std::move(signal_)}, semaphore{semaphore_} {}

BsdEventFd::~BsdEventFd() = default;

std::pair<std::shared_ptr<BsdEventFd>, Errno> BsdEventFd::Create(u64 initval, u32 flags) {
    if (initval > (std::numeric_limits<u32>::max)()) {
        return {nullptr, Errno::INVAL};
    }

    auto signal_socket = std::make_unique<Network::Socket>();
    Network::Errno err = signal_socket->Initialize(Network::Domain::INET, Network::Type::DGRAM,
                                                   Network::Protocol::UDP);
    if (err == Network::Errno::SUCCESS) {
        err = signal_socket->Bind({Network::Domain::INET, {127, 0, 0, 1}, 0});
    }
    if (err == Network::Errno::SUCCESS) {
        const auto [addr, name_err] = signal_socket->GetSockName();
        err = name_err == Network::Errno::SUCCESS ? signal_socket->Connect(addr) : name_err;
    }
    if (err == Network::Errno::SUCCESS) {
        err = signal_socket->SetNonBlock(true);
    }
    if (err != Network::Errno::SUCCESS) {
        LOG_ERROR(Service, "Failed to create eventfd signal socket");
        return {nullptr, Translate(err)};
    }

    std::shared_ptr<BsdEventFd> eventfd{
        new BsdEventFd(std::move(signal_socket), (flags & FLAG_SEMAPHORE) != 0)};
    if (initval != 0) {
        std::scoped_lock lk{eventfd->mutex};
        eventfd->counter = initval;
        if (const Errno signal_err = eventfd->Signal(); signal_err != Errno::SUCCESS) {
            return {nullptr, signal_err};
        }
    }
    return {std::move(eventfd), Errno::SUCCESS};
}

std::pair<s32, Errno> BsdEventFd::Read(std::span<u8> buffer, bool nonblock) {
    if (buffer.size() < sizeof(u64)) {
        return {-1, Errno::INVAL};
    }

    while (true) {
        {
            std::scoped_lock lk{mutex};
            if (counter != 0) {
                const u64 value = semaphore ? 1 : counter;
                counter -= value;
                if (counter == 0) {
                    Unsignal();
                }
                std::memcpy(buffer.data(), &value, sizeof(value));
                return {static_cast<s32>(sizeof(value)), Errno::SUCCESS};
            }
        }
        if (nonblock) {
            return {-1, Errno::AGAIN};
        }

        std::vector<Network::PollFD> pollfds{{
            .socket = signal.get(),
            .events = Network::PollEvents::In,
            .revents = Network::PollEvents{},
        }};
        const auto [ret, err] = Network::Poll(pollfds, -1);
        if (ret < 0) {
            return {-1, Translate(err)};
        }
        if (True(pollfds[0].revents & Network::PollEvents::Err)) {
            return {-1, Errno::IO};
        }
        if (False(pollfds[0].revents & Network::PollEvents::In)) {
            // Woken by Network::InterruptSocketOperations (emulation shutdown).
            return {-1, Errno::INTR};
        }
    }
}

std::pair<s32, Errno> BsdEventFd::Write(std::span<const u8> buffer) {
    if (buffer.size() < sizeof(u64)) {
        return {-1, Errno::INVAL};
    }
    u64 value;
    std::memcpy(&value, buffer.data(), sizeof(value));
    if (value == (std::numeric_limits<u64>::max)()) {
        return {-1, Errno::INVAL};
    }

    std::scoped_lock lk{mutex};
    if (value > MAX_COUNTER - counter) {
        // A blocking writer would have to wait for a reader here; no title is known to fill the
        // counter, so report it as full instead.
        return {-1, Errno::AGAIN};
    }
    const bool was_zero = counter == 0;
    counter += value;
    if (was_zero && counter != 0) {
        if (const Errno err = Signal(); err != Errno::SUCCESS) {
            counter -= value;
            return {-1, err};
        }
    }
    return {static_cast<s32>(sizeof(value)), Errno::SUCCESS};
}

Errno BsdEventFd::Signal() {
    static constexpr u8 token = 1;
    const auto [ret, err] = signal->Send(std::span{&token, 1}, 0);
    if (ret != 1) {
        LOG_ERROR(Service, "Failed to signal eventfd");
        return err != Network::Errno::SUCCESS ? Translate(err) : Errno::IO;
    }
    return Errno::SUCCESS;
}

void BsdEventFd::Unsignal() {
    u8 token{};
    signal->Recv(0, std::span{&token, 1});
}

} // namespace Service::Sockets
