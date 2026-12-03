#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include "tcp_server.hpp"

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }

    std::cerr << "FAIL: " << file << ':' << line << " -> " << expression << '\n';
    ++failures;
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

using namespace std::chrono_literals;

constexpr char SOH = '\x01';

// ---------------------------------------------------------------------------
// Tiny cross-platform client
// ---------------------------------------------------------------------------

#ifdef _WIN32
using Sock = SOCKET;
constexpr Sock kBad = INVALID_SOCKET;
void closeSock(Sock s) { ::closesocket(s); }
struct NetInit {
    NetInit() { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); }
    ~NetInit() { WSACleanup(); }
};
#else
using Sock = int;
constexpr Sock kBad = -1;
void closeSock(Sock s) { ::close(s); }
struct NetInit {};
#endif

[[nodiscard]] Sock connectTo(std::uint16_t port) {
    const Sock s = ::socket(AF_INET, SOCK_STREAM, 0);

    if (s == kBad) {
        return kBad;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::connect(s, reinterpret_cast<const sockaddr*>(&addr),
                  sizeof(addr)) != 0) {
        closeSock(s);
        return kBad;
    }

    int one = 1;
    ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY,
                 reinterpret_cast<const char*>(&one), sizeof(one));

    return s;
}

void sendAll(Sock s, std::string_view data) {
    std::size_t sent = 0;

    while (sent < data.size()) {
        const auto n = ::send(
            s, data.data() + sent,
#ifdef _WIN32
            static_cast<int>(data.size() - sent),
#else
            data.size() - sent,
#endif
            0);

        if (n <= 0) {
            return;
        }

        sent += static_cast<std::size_t>(n);
    }
}

// ---------------------------------------------------------------------------
// Message builders
// ---------------------------------------------------------------------------

[[nodiscard]] std::string frame(const std::string& body, int checksum_delta = 0) {
    std::string head = "8=FIX.4.4";
    head += SOH;
    head += "9=" + std::to_string(body.size());
    head += SOH;
    head += body;

    std::uint32_t sum = 0;
    for (const char ch : head) {
        sum += static_cast<unsigned char>(ch);
    }

    sum = (sum + static_cast<std::uint32_t>(checksum_delta)) % 256U;

    std::string checksum = std::to_string(sum);
    while (checksum.size() < 3) {
        checksum.insert(checksum.begin(), '0');
    }

    return head + "10=" + checksum + SOH;
}

[[nodiscard]] std::string logon(int seq, int checksum_delta = 0) {
    std::string body;
    body += "35=A";      body += SOH;
    body += "49=SENDER"; body += SOH;
    body += "56=TARGET"; body += SOH;
    body += "34=" + std::to_string(seq); body += SOH;
    body += "52=20260816-09:20:52"; body += SOH;
    body += "98=0";      body += SOH;
    body += "108=30";    body += SOH;
    return frame(body, checksum_delta);
}

// ---------------------------------------------------------------------------
// Test harness
// ---------------------------------------------------------------------------

struct Seen {
    std::mutex mutex;
    std::vector<std::string> seq_numbers;
    std::vector<bool> valid;
    std::vector<std::string> errors;
};

struct Harness {
    explicit Harness(int max_connections = 10) {
        fix::TcpConfig config;
        config.host = "127.0.0.1";
        config.port = 0;
        config.max_connections = max_connections;
        config.read_timeout_ms = 50;

        server = std::make_unique<fix::TcpServer>(config);

        fix::MessageCallback cb;
        cb.on_message = [this](const fix::EngineResult& r) {
            std::lock_guard<std::mutex> lock(seen.mutex);
            seen.seq_numbers.emplace_back(
                r.parsed_ok() ? std::string(r.parsed.message.get(34)) : "");
            seen.valid.push_back(r.valid());
        };
        cb.on_error = [this](const std::string& e) {
            std::lock_guard<std::mutex> lock(seen.mutex);
            seen.errors.push_back(e);
        };
        server->setCallbacks(cb);

        started = server->start();
    }

    std::unique_ptr<fix::TcpServer> server;
    Seen seen;
    bool started{false};
};

template <typename Pred>
[[nodiscard]] bool waitFor(Pred pred, std::chrono::milliseconds limit = 3000ms) {
    const auto deadline = std::chrono::steady_clock::now() + limit;

    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }

    return pred();
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void test_starts_on_free_port() {
    Harness h;
    CHECK(h.started);
    CHECK(h.server->isRunning());
    CHECK(h.server->port() != 0);

    h.server->stop();
    CHECK(!h.server->isRunning());
}

void test_single_message() {
    Harness h;
    CHECK(h.started);

    const Sock c = connectTo(h.server->port());
    CHECK(c != kBad);

    sendAll(c, logon(7));

    CHECK(waitFor([&] { return h.server->getStats().messages_received == 1; }));

    {
        std::lock_guard<std::mutex> lock(h.seen.mutex);
        CHECK(h.seen.seq_numbers.size() == 1);
        CHECK(h.seen.seq_numbers.front() == "7");
        CHECK(h.seen.valid.front());
    }

    CHECK(h.server->getStats().messages_validated == 1);
    CHECK(h.server->getStats().validation_failures == 0);

    closeSock(c);
    h.server->stop();
}

void test_message_split_into_single_bytes() {
    Harness h;
    CHECK(h.started);

    const Sock c = connectTo(h.server->port());
    CHECK(c != kBad);

    const std::string msg = logon(9);

    // One byte per send, so the server sees the message across many reads.
    for (const char ch : msg) {
        sendAll(c, std::string_view(&ch, 1));
        std::this_thread::sleep_for(1ms);
    }

    CHECK(waitFor([&] { return h.server->getStats().messages_received == 1; }));
    CHECK(h.server->getStats().messages_validated == 1);
    CHECK(h.server->getStats().bytes_received == msg.size());

    closeSock(c);
    h.server->stop();
}

void test_several_messages_in_one_write() {
    Harness h;
    CHECK(h.started);

    const Sock c = connectTo(h.server->port());
    CHECK(c != kBad);

    // Two good messages and one with a wrong checksum, in a single send.
    const std::string batch = logon(1) + logon(2, /*checksum_delta=*/1) + logon(3);
    sendAll(c, batch);

    CHECK(waitFor([&] { return h.server->getStats().messages_received == 3; }));

    const auto& s = h.server->getStats();
    CHECK(s.messages_parsed == 3);
    CHECK(s.messages_validated == 2);
    CHECK(s.validation_failures == 1);

    {
        std::lock_guard<std::mutex> lock(h.seen.mutex);
        CHECK(h.seen.seq_numbers.size() == 3);
        CHECK(h.seen.seq_numbers[0] == "1");
        CHECK(h.seen.seq_numbers[1] == "2");
        CHECK(h.seen.seq_numbers[2] == "3");
        CHECK(h.seen.valid[0]);
        CHECK(!h.seen.valid[1]);
        CHECK(h.seen.valid[2]);
    }

    closeSock(c);
    h.server->stop();
}

void test_garbage_stream_is_dropped() {
    Harness h;
    CHECK(h.started);

    const Sock c = connectTo(h.server->port());
    CHECK(c != kBad);

    sendAll(c, "this is not a FIX message at all\r\n");

    CHECK(waitFor([&] { return h.server->getStats().framing_failures == 1; }));
    CHECK(h.server->getStats().messages_received == 0);

    {
        std::lock_guard<std::mutex> lock(h.seen.mutex);
        CHECK(!h.seen.errors.empty());
    }

    closeSock(c);
    h.server->stop();
}

void test_connection_limit() {
    Harness h(/*max_connections=*/1);
    CHECK(h.started);

    const Sock first = connectTo(h.server->port());
    CHECK(first != kBad);
    CHECK(waitFor([&] { return h.server->getStats().connections == 1; }));

    const Sock second = connectTo(h.server->port());
    CHECK(second != kBad);  // the TCP handshake succeeds; the server closes it

    CHECK(waitFor([&] { return h.server->getStats().rejected_connections == 1; }));
    CHECK(h.server->getStats().connections == 1);

    // The first client still works.
    sendAll(first, logon(5));
    CHECK(waitFor([&] { return h.server->getStats().messages_received == 1; }));

    if (second != kBad) {
        closeSock(second);
    }
    closeSock(first);
    h.server->stop();
}

void test_stop_returns_promptly_with_idle_client() {
    Harness h;
    CHECK(h.started);

    const Sock c = connectTo(h.server->port());
    CHECK(c != kBad);
    CHECK(waitFor([&] { return h.server->getStats().connections == 1; }));

    const auto begin = std::chrono::steady_clock::now();
    h.server->stop();
    const auto elapsed = std::chrono::steady_clock::now() - begin;

    CHECK(elapsed < 2000ms);
    CHECK(!h.server->isRunning());

    closeSock(c);
}

void test_restart_after_stop() {
    Harness h;
    CHECK(h.started);

    h.server->stop();
    CHECK(h.server->start());
    CHECK(h.server->isRunning());

    const Sock c = connectTo(h.server->port());
    CHECK(c != kBad);
    sendAll(c, logon(11));
    CHECK(waitFor([&] { return h.server->getStats().messages_validated == 1; }));

    closeSock(c);
    h.server->stop();
}

} // namespace

int main() {
    const NetInit net;

    test_starts_on_free_port();
    test_single_message();
    test_message_split_into_single_bytes();
    test_several_messages_in_one_write();
    test_garbage_stream_is_dropped();
    test_connection_limit();
    test_stop_returns_promptly_with_idle_client();
    test_restart_after_stop();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "All TCP server tests passed\n";
    return EXIT_SUCCESS;
}
