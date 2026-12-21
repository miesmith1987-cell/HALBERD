// SPDX-License-Identifier: GPL-3.0-or-later
// Netplay self-test: netplay_test host | join. Run one of each.
//   g++ -std=c++20 -Irecomp/src recomp/tools/netplay_test.cpp recomp/src/netplay.cpp -o netplay_test
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "netplay.hpp"

using namespace halberd::netplay;

int main(int argc, char** argv) {
    const bool hosting = argc > 1 && std::string(argv[1]) == "host";
    const std::string version = argc > 2 ? argv[2] : "test";
    Session s;
    std::string err;
    if (hosting) {
        s.delay = 3;
        s.boss_scale = 250;
        s.save = {1, 2, 3, 4};
        if (!host(47999, version, s, 10, err)) return std::printf("host: %s\n", err.c_str()), 1;
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (!join("127.0.0.1", 47999, version, s, 10, err)) return std::printf("join: %s\n", err.c_str()), 1;
        if (s.delay != 3 || s.boss_scale != 250 || s.save != std::vector<uint8_t>{1, 2, 3, 4}) {
            return std::printf("join: session was not copied\n"), 1;
        }
    }
    constexpr int kTicks = 2000;
    int desyncs = 0, first_desync = -1;
    for (int t = 0; t < kTicks; t++) {
        Input mine{static_cast<uint16_t>(t + (hosting ? 1000 : 5000)), static_cast<int8_t>(hosting ? -80 : 80), 0};
        // the joiner's "game" goes wrong at tick 1500, to check it is noticed
        const uint32_t hash = static_cast<uint32_t>(t) * 31 + (!hosting && t >= 1500 ? 1 : 0);
        Tick out;
        if (!exchange(mine, hash, out)) return std::printf("lost at tick %d\n", t), 1;
        const uint16_t h = t < 3 ? 0 : static_cast<uint16_t>(t - 3 + 1000);
        const uint16_t j = t < 3 ? 0 : static_cast<uint16_t>(t - 3 + 5000);
        const int hx = t < 3 ? 0 : -80;
        if (out.host.buttons != h || out.joiner.buttons != j || out.host.x != hx) {
            return std::printf("wrong input at tick %d\n", t), 1;
        }
        if (out.desync) {
            desyncs++;
            if (first_desync < 0) first_desync = t;
        }
    }
    std::printf("%s: %d ticks ok, desync first seen at tick %d (%d ticks)\n", hosting ? "host" : "join", kTicks,
                first_desync, desyncs);
    // the peer may still be reading its last packets
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    close();
    return 0;
}
