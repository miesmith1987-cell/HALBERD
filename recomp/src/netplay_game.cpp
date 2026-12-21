// SPDX-License-Identifier: GPL-3.0-or-later
//
// Online play's game side (the network side: netplay.cpp). The host is
// player 1 and the joiner player 2, through HALBERD's co-op. Once per game
// update, where the game copies its controllers to its players
// (func_80003DC0), the two PCs swap inputs and each gives its game the same
// two controllers.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <thread>

#include "halberd.hpp"
#include "netplay.hpp"
#include "settings.hpp"

namespace {

namespace net = halberd::netplay;

// kirby.us.data.syms.toml
constexpr uint32_t kRngSeeds = 0x8003E320;  // mathDetRNGSeed, mathRNGSeed
constexpr uint32_t kKirbyHp = 0x800D6E50;
constexpr uint32_t kPosX = 0x800E25D0, kPosY = 0x800E2790;  // gEntitiesNextPos{X,Y}Array
constexpr uint32_t kPlayerControllers = 0x80048F20;        // 0x10 bytes each

struct Held {
    uint16_t held = 0;
    int repeat = 0;
};
Held g_held[2];
bool g_desync_reported = false;

uint32_t& word(uint8_t* rdram, uint32_t a) { return *reinterpret_cast<uint32_t*>(rdram + (a & 0x00FFFFFC)); }
uint16_t& half(uint8_t* rdram, uint32_t a) { return *reinterpret_cast<uint16_t*>(rdram + ((a & 0x00FFFFFF) ^ 2)); }
uint8_t& byte(uint8_t* rdram, uint32_t a) { return rdram[(a & 0x00FFFFFF) ^ 3]; }

// A fingerprint of game state that must match on both PCs.
uint32_t state_hash(uint8_t* rdram) {
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
    mix(word(rdram, kRngSeeds));
    mix(word(rdram, kRngSeeds + 4));
    mix(word(rdram, kKirbyHp));
    for (uint32_t i = 0; i < 8; i++) {
        mix(word(rdram, kPosX + 4 * i));
        mix(word(rdram, kPosY + 4 * i));
    }
    return h;
}

void write_player(uint8_t* rdram, int i) {
    uint16_t buttons = 0;
    float x = 0.0f, y = 0.0f;
    if (!halberd::input_get(i, &buttons, &x, &y)) return;
    Held& h = g_held[i];
    const uint16_t pressed = buttons & ~h.held;
    const uint16_t released = h.held & ~buttons;
    uint16_t held_long = 0;  // auto-repeat, as co-op's update_pads does it
    if (buttons != h.held) {
        held_long = pressed;
        h.repeat = 15;
    } else if (--h.repeat <= 0) {
        held_long = buttons;
        h.repeat = 4;
    }
    h.held = buttons;
    const uint32_t a = kPlayerControllers + 0x10 * i;
    half(rdram, a) = buttons;
    half(rdram, a + 2) = pressed;
    half(rdram, a + 4) = held_long;
    half(rdram, a + 6) = released;
    byte(rdram, a + 8) = static_cast<uint8_t>(static_cast<int8_t>(std::lround(x * 80.0f)));
    byte(rdram, a + 9) = static_cast<uint8_t>(static_cast<int8_t>(std::lround(y * 80.0f)));
}

int8_t stick(float v) { return static_cast<int8_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f)); }

std::filesystem::path save_file() {
    std::u8string name = halberd::kGameId;
    name += u8".bin";
    return halberd::options().data_dir / "saves" / name;
}

std::vector<uint8_t> read_save() {
    std::ifstream in(save_file(), std::ios::binary);
    if (!in) return {};
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

bool halberd::netplay_setup(std::string& error) {
    const Options& opt = options();
    Settings& s = settings_for_menu();
    std::error_code ec;
    std::filesystem::create_directories(save_file().parent_path(), ec);
    net::Session session;

    if (opt.net_host) {
        // The first time, start from the solo save.
        if (!std::filesystem::exists(save_file(), ec)) {
            const auto solo = default_data_dir() / "saves" / save_file().filename();
            std::filesystem::copy_file(solo, save_file(), ec);
        }
        session.delay = static_cast<uint8_t>(std::clamp(opt.net_delay, 1, 30));
        session.kirby_speed_enabled = s.kirby_speed_enabled;
        session.infinite_flight = s.infinite_flight;
        session.friendly_fire = s.coop_friendly_fire;
        session.kirby_speed_percent = static_cast<uint16_t>(std::lround(s.kirby_speed * 100.0));
        session.boss_scale = static_cast<uint16_t>(s.coop_boss_scale);
        session.flight_exhaustion = static_cast<uint16_t>(s.coop_flight_exhaustion);
        session.save = read_save();
        fprintf(stdout, "[halberd] online: waiting up to 10 minutes on TCP port %u\n", opt.net_port);
        fflush(stdout);
        if (!net::host(opt.net_port, kVersion, session, 600, error)) return false;
    } else {
        // The host may still be starting: keep trying for two minutes.
        const auto until = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        while (!net::join(opt.net_join, opt.net_port, kVersion, session, 30, error)) {
            if (std::chrono::steady_clock::now() >= until) return false;
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        // Play on a copy of the host's save. What was here is kept aside, and
        // librecomp's backup goes too, or it would be loaded for a missing save.
        const auto kept = std::filesystem::path(save_file()) += ".before-online";
        std::filesystem::copy_file(save_file(), kept, std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(save_file(), ec);
        std::filesystem::remove(std::filesystem::path(save_file()) += ".bak", ec);
        if (!session.save.empty()) {
            std::ofstream out(save_file(), std::ios::binary);
            out.write(reinterpret_cast<const char*>(session.save.data()),
                      static_cast<std::streamsize>(session.save.size()));
            if (!out) {
                error = "the host's save could not be written";
                net::close();
                return false;
            }
        }
    }

    s.coop = true;
    s.kirby_speed_enabled = session.kirby_speed_enabled != 0;
    s.infinite_flight = session.infinite_flight != 0;
    s.coop_friendly_fire = session.friendly_fire != 0;
    s.kirby_speed = session.kirby_speed_percent / 100.0;
    s.coop_boss_scale = session.boss_scale;
    s.coop_flight_exhaustion = session.flight_exhaustion;
    fprintf(stdout, "[halberd] online: connected, you are player %d, delay %d\n", opt.net_host ? 1 : 2,
            session.delay);
    fflush(stdout);
    return true;
}

void halberd::netplay_around_players(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    input_sync_game_ports(rdram, ctx);
    original(rdram, ctx);
    if (!net::active()) return;

    uint16_t buttons = 0;
    float x = 0.0f, y = 0.0f;
    input_net_local(&buttons, &x, &y);
    net::Tick tick;
    if (!net::exchange({buttons, stick(x), stick(y)}, state_hash(rdram), tick, 30000)) {
        fprintf(stdout, "[halberd] online: the other player is gone; playing on alone\n");
        fflush(stdout);
        return;
    }
    input_net_set(0, tick.host.buttons, tick.host.x / 127.0f, tick.host.y / 127.0f);
    input_net_set(1, tick.joiner.buttons, tick.joiner.x / 127.0f, tick.joiner.y / 127.0f);
    write_player(rdram, 0);
    write_player(rdram, 1);
    if (tick.desync && !g_desync_reported) {
        g_desync_reported = true;
        fprintf(stdout, "[halberd] online: DESYNC - the two games no longer match; restart both\n");
        fflush(stdout);
    }
}
