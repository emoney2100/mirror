// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <mutex>
#include <span>
#include <utility>

#include "core/hle/service/sockets/sockets.h"

import common.types;

namespace Network {
class Socket;
}

namespace Service::Sockets {

/// Emulated eventfd object as returned by bsd EventFd (7.0.0+).
/// The counter is kept here; a loopback UDP socket carries a single datagram while the counter is
/// non-zero so the object can be polled together with regular sockets by Network::Poll.
class BsdEventFd {
public:
    static constexpr u32 FLAG_SEMAPHORE = 0x1;

    ~BsdEventFd();

    static std::pair<std::shared_ptr<BsdEventFd>, Errno> Create(u64 initval, u32 flags);

    std::pair<s32, Errno> Read(std::span<u8> buffer, bool nonblock);
    std::pair<s32, Errno> Write(std::span<const u8> buffer);

    Network::Socket* GetPollSocket() const {
        return signal.get();
    }

private:
    BsdEventFd(std::unique_ptr<Network::Socket> signal_, bool semaphore_);

    Errno Signal();
    void Unsignal();

    std::mutex mutex;
    std::unique_ptr<Network::Socket> signal;
    u64 counter = 0;
    bool semaphore = false;
};

} // namespace Service::Sockets
