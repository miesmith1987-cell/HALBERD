// SPDX-License-Identifier: GPL-3.0-or-later
// See netplay.hpp.

#include "netplay.hpp"

#include <chrono>
#include <cstring>
#include <deque>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace halberd::netplay {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNone = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
bool startup() {
    static const bool ok = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    return ok;
}
constexpr int kSendFlags = 0;
#else
using Socket = int;
constexpr Socket kNone = -1;
void close_socket(Socket s) { ::close(s); }
bool startup() { return true; }
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
#endif

using Clock = std::chrono::steady_clock;

constexpr uint32_t kMagic = 0x4B36344E;  // "K64N"
constexpr uint32_t kProtocol = 1;
constexpr uint32_t kMaxSave = 0x20000;
constexpr size_t kPacket = 12;  // tick u32, buttons u16, x, y, hash u32

Socket g_sock = kNone;
bool g_host = false;
uint32_t g_delay = 0;
uint32_t g_tick = 0;
std::deque<Input> g_local;     // inputs for ticks g_tick .. g_tick + delay
std::deque<uint32_t> g_hashes; // own state hashes not yet compared

Clock::time_point after_ms(int ms) { return Clock::now() + std::chrono::milliseconds(ms); }

bool wait_readable(Socket s, Clock::time_point until) {
    auto left = std::chrono::duration_cast<std::chrono::microseconds>(until - Clock::now()).count();
    if (left < 0) left = 0;
    timeval tv{};
    tv.tv_sec = static_cast<long>(left / 1000000);
    tv.tv_usec = static_cast<long>(left % 1000000);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s, &set);
    return select(static_cast<int>(s) + 1, &set, nullptr, nullptr, &tv) > 0;
}

bool send_all(const void* data, size_t n) {
    const char* p = static_cast<const char*>(data);
    while (n > 0) {
        const auto sent = send(g_sock, p, static_cast<int>(n), kSendFlags);
        if (sent <= 0) return false;
        p += sent;
        n -= static_cast<size_t>(sent);
    }
    return true;
}

bool recv_all(void* data, size_t n, Clock::time_point until) {
    char* p = static_cast<char*>(data);
    while (n > 0) {
        if (!wait_readable(g_sock, until)) return false;
        const auto got = recv(g_sock, p, static_cast<int>(n), 0);
        if (got <= 0) return false;
        p += got;
        n -= static_cast<size_t>(got);
    }
    return true;
}

// Integers go big-endian.
void put(std::vector<uint8_t>& b, uint32_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; i--) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint32_t get(const uint8_t*& p, int bytes) {
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v = (v << 8) | *p++;
    return v;
}

bool send_block(const std::vector<uint8_t>& b) {
    std::vector<uint8_t> len;
    put(len, static_cast<uint32_t>(b.size()), 4);
    return send_all(len.data(), len.size()) && send_all(b.data(), b.size());
}
bool recv_block(std::vector<uint8_t>& b, uint32_t max, Clock::time_point until) {
    uint8_t len[4];
    if (!recv_all(len, 4, until)) return false;
    const uint8_t* p = len;
    const uint32_t n = get(p, 4);
    if (n > max) return false;
    b.resize(n);
    return n == 0 || recv_all(b.data(), n, until);
}

std::vector<uint8_t> hello(const std::string& version) {
    std::vector<uint8_t> b;
    put(b, kMagic, 4);
    put(b, kProtocol, 4);
    b.insert(b.end(), version.begin(), version.end());
    return b;
}

void start(uint32_t delay) {
    int one = 1;
    setsockopt(g_sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    g_delay = delay;
    g_tick = 0;
    g_local.assign(delay, Input{});  // nothing is pressed in the first `delay` ticks
    g_hashes.clear();
}

bool fail(std::string& error, const char* why) {
    error = why;
    close();
    return false;
}

} // namespace

bool host(uint16_t port, const std::string& version, const Session& s, int timeout_s, std::string& error) {
    close();
    if (!startup()) return fail(error, "networking could not be started");
    if (s.delay < 1 || s.delay > 30) return fail(error, "the delay must be 1 to 30");
    if (s.save.size() > kMaxSave) return fail(error, "the save file is too large");
    Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == kNone) return fail(error, "no socket");
    int one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(listener, 1) != 0) {
        close_socket(listener);
        return fail(error, "the port cannot be opened (already in use?)");
    }
    const auto until = after_ms(timeout_s * 1000);
    if (wait_readable(listener, until)) g_sock = accept(listener, nullptr, nullptr);
    close_socket(listener);
    if (g_sock == kNone) return fail(error, "nobody connected in time");

    std::vector<uint8_t> theirs;
    const auto shake = after_ms(15000);
    if (!recv_block(theirs, 256, shake) || theirs != hello(version)) {
        return fail(error, "the other side is not the same version of this program");
    }
    std::vector<uint8_t> b;
    put(b, s.delay, 1);
    put(b, s.kirby_speed_enabled, 1);
    put(b, s.infinite_flight, 1);
    put(b, s.friendly_fire, 1);
    put(b, s.kirby_speed_percent, 2);
    put(b, s.boss_scale, 2);
    put(b, s.flight_exhaustion, 2);
    b.insert(b.end(), s.save.begin(), s.save.end());
    if (!send_block(hello(version)) || !send_block(b)) return fail(error, "the connection dropped");
    g_host = true;
    start(s.delay);
    return true;
}

bool join(const std::string& address, uint16_t port, const std::string& version, Session& s, int timeout_s,
          std::string& error) {
    close();
    if (!startup()) return fail(error, "networking could not be started");
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(address.c_str(), std::to_string(port).c_str(), &hints, &found) != 0 || found == nullptr) {
        return fail(error, "the address was not found");
    }
    g_sock = socket(found->ai_family, found->ai_socktype, found->ai_protocol);
    const bool connected = g_sock != kNone &&
                           connect(g_sock, found->ai_addr, static_cast<int>(found->ai_addrlen)) == 0;
    freeaddrinfo(found);
    if (!connected) return fail(error, "could not connect (is the host waiting, and the port forwarded?)");

    const auto until = after_ms(timeout_s * 1000);
    std::vector<uint8_t> theirs, b;
    if (!send_block(hello(version)) || !recv_block(theirs, 256, until) || theirs != hello(version) ||
        !recv_block(b, kMaxSave + 10, until) || b.size() < 10) {
        return fail(error, "the host did not answer, or runs a different version");
    }
    const uint8_t* p = b.data();
    s.delay = static_cast<uint8_t>(get(p, 1));
    s.kirby_speed_enabled = static_cast<uint8_t>(get(p, 1));
    s.infinite_flight = static_cast<uint8_t>(get(p, 1));
    s.friendly_fire = static_cast<uint8_t>(get(p, 1));
    s.kirby_speed_percent = static_cast<uint16_t>(get(p, 2));
    s.boss_scale = static_cast<uint16_t>(get(p, 2));
    s.flight_exhaustion = static_cast<uint16_t>(get(p, 2));
    s.save.assign(b.begin() + 10, b.end());
    if (s.delay < 1 || s.delay > 30) return fail(error, "the host sent a bad delay");
    g_host = false;
    start(s.delay);
    return true;
}

bool active() { return g_sock != kNone; }
bool is_host() { return g_host; }

bool exchange(const Input& local, uint32_t state_hash, Tick& out, int timeout_ms) {
    if (!active()) return false;
    std::vector<uint8_t> b;
    put(b, g_tick, 4);
    put(b, local.buttons, 2);
    put(b, static_cast<uint8_t>(local.x), 1);
    put(b, static_cast<uint8_t>(local.y), 1);
    put(b, state_hash, 4);
    if (!send_all(b.data(), b.size())) {
        close();
        return false;
    }
    g_local.push_back(local);
    g_hashes.push_back(state_hash);

    // Packet n carries the input for tick n + delay and the hash at tick n.
    Input remote{};
    out.desync = false;
    if (g_tick >= g_delay) {
        uint8_t in[kPacket];
        if (!recv_all(in, sizeof(in), after_ms(timeout_ms))) {
            close();
            return false;
        }
        const uint8_t* p = in;
        const uint32_t tick = get(p, 4);
        remote.buttons = static_cast<uint16_t>(get(p, 2));
        remote.x = static_cast<int8_t>(get(p, 1));
        remote.y = static_cast<int8_t>(get(p, 1));
        const uint32_t hash = get(p, 4);
        if (tick != g_tick - g_delay) {
            close();
            return false;
        }
        out.desync = hash != g_hashes.front();
        g_hashes.pop_front();
    }
    const Input mine = g_local.front();
    g_local.pop_front();
    out.host = g_host ? mine : remote;
    out.joiner = g_host ? remote : mine;
    g_tick++;
    return true;
}

void close() {
    if (g_sock != kNone) {
        close_socket(g_sock);
        g_sock = kNone;
    }
}

} // namespace halberd::netplay
