// SPDX-License-Identifier: GPL-3.0-or-later
//
// Two-player online play: delay-based lockstep over one TCP connection.
// Both PCs run the game; only controller states cross the network. The host
// is player 1, the joiner player 2. This file has no SDL or game
// dependencies, so it can be tested on its own (recomp/tools/netplay_test.cpp).

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace halberd::netplay {

struct Input {
    uint16_t buttons = 0;
    int8_t x = 0;
    int8_t y = 0;
};

// What the host decides and the joiner copies, so both run the same game.
struct Session {
    uint8_t delay = 4;  // game updates between pressing and acting (1-30)
    uint8_t kirby_speed_enabled = 0;
    uint8_t infinite_flight = 0;
    uint8_t friendly_fire = 0;
    uint16_t kirby_speed_percent = 150;
    uint16_t boss_scale = 100;
    uint16_t flight_exhaustion = 100;
    std::vector<uint8_t> save;  // the host's save file (empty: none yet)
};

struct Tick {
    Input host;
    Input joiner;
    bool desync = false;  // the two games' state hashes differed
};

// Both block until the other side is there or timeout_s passes. `version`
// must match. On failure they return false and fill `error`.
bool host(uint16_t port, const std::string& version, const Session& session, int timeout_s, std::string& error);
bool join(const std::string& address, uint16_t port, const std::string& version, Session& session, int timeout_s,
          std::string& error);

bool active();
bool is_host();

// Once per game update: sends this PC's input (it takes effect `delay`
// updates from now) and returns both players' inputs for this update.
// False, and no longer active, if the other side is gone.
bool exchange(const Input& local, uint32_t state_hash, Tick& out, int timeout_ms = 10000);

void close();

} // namespace halberd::netplay
