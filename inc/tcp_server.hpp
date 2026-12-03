#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "fix_engine.hpp"

namespace fix {

struct TcpConfig {
    std::string host = "0.0.0.0";

    // 0 asks the OS for a free port; read it back with TcpServer::port().
    std::uint16_t port = 9876;

    // Connections beyond this are accepted and immediately closed.
    int max_connections = 10;

    // Size of each recv() call, in bytes.
    int buffer_size = 4096;

    // How long an idle client thread waits in select() before re-checking
    // whether the server is stopping.
    int read_timeout_ms = 1000;
};

// Callbacks run on the per-client threads, concurrently, so they must be
// thread-safe. Set them before start(). Views inside the arguments point
// into the client's receive buffer and are only valid during the call.
struct MessageCallback {
    // Every framed message, before parsing.
    std::function<void(std::string_view raw_message)> on_raw_message;

    // Every framed message after parsing and validation.
    std::function<void(const EngineResult& result)> on_message;

    std::function<void(const std::string& error)> on_error;
};

// A threaded FIX TCP acceptor. Each connection gets its own FixEngine, so
// messages split across arbitrary TCP reads, or several messages in one
// read, are framed correctly by the engine's incremental ingestion buffer
// (BodyLength and CheckSum), not by guessing delimiters.
//
// Works on POSIX sockets and on Winsock.
class TcpServer {
public:
    explicit TcpServer(const TcpConfig& config = TcpConfig());
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    void setCallbacks(const MessageCallback& callbacks);

    bool start();
    void stop();
    [[nodiscard]] bool isRunning() const;

    // The bound port (useful when TcpConfig::port is 0). Valid after a
    // successful start().
    [[nodiscard]] std::uint16_t port() const;

    struct Stats {
        std::atomic<std::uint64_t> messages_received{0};   // framed messages
        std::atomic<std::uint64_t> messages_parsed{0};     // parsed OK
        std::atomic<std::uint64_t> messages_validated{0};  // parsed and valid
        std::atomic<std::uint64_t> validation_failures{0}; // parsed, invalid
        std::atomic<std::uint64_t> parse_failures{0};      // framed, unparseable
        std::atomic<std::uint64_t> framing_failures{0};    // stream dropped
        std::atomic<std::uint64_t> bytes_received{0};
        std::atomic<std::uint64_t> connections{0};         // accepted
        std::atomic<std::uint64_t> rejected_connections{0};
    };

    [[nodiscard]] const Stats& getStats() const { return stats_; }

private:
    struct Client;

    void acceptLoop();
    void clientLoop(Client* client);
    bool feedClient(FixEngine& engine, std::span<const std::byte> bytes);
    void handleMessage(const EngineResult& result);
    void reportError(const std::string& message) const;
    void reapFinishedLocked();

    TcpConfig config_;
    MessageCallback callbacks_;

    std::atomic<bool> running_{false};
    std::thread accept_thread_;
    std::intptr_t server_socket_ = -1;
    std::uint16_t bound_port_ = 0;

    std::mutex clients_mutex_;
    std::list<std::unique_ptr<Client>> clients_;

    Stats stats_;
};

} // namespace fix
