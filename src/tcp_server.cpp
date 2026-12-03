#include "tcp_server.hpp"

#include <algorithm>
#include <cstring>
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
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <unistd.h>

#  include <cerrno>
#endif

namespace fix {

struct TcpServer::Client {
    std::thread thread;
    std::intptr_t socket{-1};  // guarded by clients_mutex_
    bool done{false};          // guarded by clients_mutex_
};

namespace {

#ifdef _WIN32

using NativeSocket = SOCKET;
using SockLen = int;
constexpr NativeSocket kInvalid = INVALID_SOCKET;

struct WinsockSession {
    WinsockSession() {
        WSADATA data;
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }

    ~WinsockSession() {
        if (ok) {
            WSACleanup();
        }
    }

    bool ok{false};
};

bool networkingReady() {
    static WinsockSession session;
    return session.ok;
}

void closeSocket(NativeSocket s) { ::closesocket(s); }
void shutdownSocket(NativeSocket s) { ::shutdown(s, SD_BOTH); }

std::string lastError() {
    return "socket error " + std::to_string(WSAGetLastError());
}

#else

using NativeSocket = int;
using SockLen = socklen_t;
constexpr NativeSocket kInvalid = -1;

bool networkingReady() { return true; }

void closeSocket(NativeSocket s) { ::close(s); }
void shutdownSocket(NativeSocket s) { ::shutdown(s, SHUT_RDWR); }

std::string lastError() { return std::strerror(errno); }

#endif

[[nodiscard]] NativeSocket toNative(std::intptr_t handle) {
    return static_cast<NativeSocket>(handle);
}

[[nodiscard]] std::intptr_t toHandle(NativeSocket s) {
    return static_cast<std::intptr_t>(s);
}

// Returns >0 if readable, 0 on timeout, <0 on error.
#if defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wold-style-cast"
#  pragma GCC diagnostic ignored "-Wuseless-cast"
#endif
[[nodiscard]] int waitReadable(NativeSocket s, int timeout_ms) {

    int result = 0;

    do {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(s, &set);

        timeval tv{};
        tv.tv_sec = static_cast<decltype(tv.tv_sec)>(timeout_ms / 1000);
        tv.tv_usec = static_cast<decltype(tv.tv_usec)>(
            (timeout_ms % 1000) * 1000);

#ifdef _WIN32
        result = ::select(0, &set, nullptr, nullptr, &tv);
#else
        result = ::select(s + 1, &set, nullptr, nullptr, &tv);
#endif

#ifndef _WIN32
    } while (result < 0 && errno == EINTR);
#else
    } while (false);
#endif

    return result;
}
#if defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

[[nodiscard]] long receiveSome(NativeSocket s, char* buffer, std::size_t size) {
#ifdef _WIN32
    return ::recv(s, buffer, static_cast<int>(size), 0);
#else
    return static_cast<long>(::recv(s, buffer, size, 0));
#endif
}

} // namespace

TcpServer::TcpServer(const TcpConfig& config) : config_(config) {}

TcpServer::~TcpServer() {
    stop();
}

void TcpServer::setCallbacks(const MessageCallback& callbacks) {
    callbacks_ = callbacks;
}

void TcpServer::reportError(const std::string& message) const {
    if (callbacks_.on_error) {
        callbacks_.on_error(message);
    }
}

bool TcpServer::isRunning() const {
    return running_;
}

std::uint16_t TcpServer::port() const {
    return bound_port_;
}

bool TcpServer::start() {

    if (running_) {
        return false;
    }

    if (!networkingReady()) {
        reportError("Failed to initialise the socket library");
        return false;
    }

    const NativeSocket sock = ::socket(AF_INET, SOCK_STREAM, 0);

    if (sock == kInvalid) {
        reportError("Failed to create server socket: " + lastError());
        return false;
    }

#ifndef _WIN32
    // On POSIX this lets the server restart without waiting out TIME_WAIT.
    // On Windows SO_REUSEADDR would allow a second process to hijack the
    // port, so it is not set there.
    {
        int opt = 1;

        if (::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                         &opt, sizeof(opt)) < 0) {

            reportError("Failed to set socket options: " + lastError());
            closeSocket(sock);
            return false;
        }
    }
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config_.port);

    if (::inet_pton(AF_INET, config_.host.c_str(), &addr.sin_addr) != 1) {
        reportError("Invalid host address: " + config_.host);
        closeSocket(sock);
        return false;
    }

    if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr),
               sizeof(addr)) < 0) {

        reportError("Failed to bind socket: " + lastError());
        closeSocket(sock);
        return false;
    }

    if (::listen(sock, config_.max_connections) < 0) {
        reportError("Failed to listen: " + lastError());
        closeSocket(sock);
        return false;
    }

    sockaddr_in bound{};
    SockLen bound_len = sizeof(bound);

    if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound),
                      &bound_len) == 0) {

        bound_port_ = ntohs(bound.sin_port);
    } else {
        bound_port_ = config_.port;
    }

    server_socket_ = toHandle(sock);
    running_ = true;
    accept_thread_ = std::thread(&TcpServer::acceptLoop, this);

    return true;
}

void TcpServer::stop() {

    if (!running_.exchange(false)) {
        return;
    }

    // The accept loop polls running_ every 100 ms.
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }

    if (server_socket_ != -1) {
        closeSocket(toNative(server_socket_));
        server_socket_ = -1;
    }

    // Wake every client thread out of select()/recv(), then join them.
    // The list is moved out first because exiting client threads take
    // clients_mutex_.
    std::list<std::unique_ptr<Client>> pending;

    {
        std::lock_guard<std::mutex> lock(clients_mutex_);

        for (auto& client : clients_) {
            if (client->socket != -1) {
                shutdownSocket(toNative(client->socket));
            }
        }

        pending.swap(clients_);
    }

    for (auto& client : pending) {
        if (client->thread.joinable()) {
            client->thread.join();
        }
    }
}

void TcpServer::reapFinishedLocked() {

    for (auto it = clients_.begin(); it != clients_.end();) {

        if ((*it)->done) {
            if ((*it)->thread.joinable()) {
                (*it)->thread.join();
            }

            it = clients_.erase(it);
        } else {
            ++it;
        }
    }
}

void TcpServer::acceptLoop() {

    const NativeSocket listener = toNative(server_socket_);

    while (running_) {

        const int ready = waitReadable(listener, 100);

        if (ready < 0) {
            if (running_) {
                reportError("select failed: " + lastError());
            }
            break;
        }

        if (ready == 0) {
            continue;
        }

        sockaddr_in peer{};
        SockLen peer_len = sizeof(peer);

        const NativeSocket accepted = ::accept(
            listener,
            reinterpret_cast<sockaddr*>(&peer),
            &peer_len);

        if (accepted == kInvalid) {
            if (running_) {
                reportError("accept failed: " + lastError());
            }
            continue;
        }

        std::lock_guard<std::mutex> lock(clients_mutex_);

        reapFinishedLocked();

        const auto active = static_cast<int>(std::count_if(
            clients_.begin(), clients_.end(),
            [](const auto& c) { return !c->done; }));

        if (active >= config_.max_connections) {
            ++stats_.rejected_connections;
            closeSocket(accepted);
            continue;
        }

        ++stats_.connections;

        auto client = std::make_unique<Client>();
        client->socket = toHandle(accepted);

        Client* raw = client.get();
        client->thread = std::thread(&TcpServer::clientLoop, this, raw);

        clients_.push_back(std::move(client));
    }
}

void TcpServer::clientLoop(Client* client) {

    FixEngine engine;

    const std::size_t buffer_size = static_cast<std::size_t>(
        std::max(config_.buffer_size, 1));

    std::vector<char> buffer(buffer_size);

    NativeSocket sock{};

    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        sock = toNative(client->socket);
    }

    while (running_) {

        const int ready = waitReadable(sock, config_.read_timeout_ms);

        if (ready < 0) {
            break;
        }

        if (ready == 0) {
            continue;
        }

        const long received = receiveSome(sock, buffer.data(), buffer.size());

        if (received <= 0) {
            // 0 = orderly shutdown by the peer; <0 = error or stop() woke us.
            break;
        }

        const auto count = static_cast<std::size_t>(received);

        stats_.bytes_received += static_cast<std::uint64_t>(count);

        const std::span<const char> chars(buffer.data(), count);

        if (!feedClient(engine, std::as_bytes(chars))) {
            break;
        }
    }

    std::lock_guard<std::mutex> lock(clients_mutex_);

    closeSocket(sock);
    client->socket = -1;
    client->done = true;
}

bool TcpServer::feedClient(
    FixEngine& engine,
    std::span<const std::byte> bytes) {

    EngineResult result = engine.feed(bytes);

    // One recv() can complete several messages, so keep draining until the
    // engine needs more bytes.
    for (;;) {

        if (result.ready()) {
            handleMessage(result);
            engine.consume();
            result = engine.process();
            continue;
        }

        if (result.failed()) {
            ++stats_.framing_failures;

            reportError(
                result.ingestion.status == IngestionStatus::BufferFull
                    ? "Message exceeds the receive buffer capacity; "
                      "dropping connection"
                    : "Malformed FIX framing; dropping connection");

            return false;
        }

        return true;  // need more data
    }
}

void TcpServer::handleMessage(const EngineResult& result) {

    ++stats_.messages_received;

    if (callbacks_.on_raw_message) {
        callbacks_.on_raw_message(result.ingestion.message);
    }

    if (!result.parsed_ok()) {
        ++stats_.parse_failures;
    } else {
        ++stats_.messages_parsed;

        if (result.valid()) {
            ++stats_.messages_validated;
        } else {
            ++stats_.validation_failures;
        }
    }

    if (callbacks_.on_message) {
        callbacks_.on_message(result);
    }
}

} // namespace fix
