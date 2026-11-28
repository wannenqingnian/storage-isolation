// SPDX-License-Identifier: Apache-2.0
#include "posix/server.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstdio>

#include "core/protocol.h"

namespace yg {
namespace posix {

namespace pkg = yg::storage_isolation::v1;

namespace {

constexpr int kMaxEvents = 32;
constexpr size_t kReadChunk = 16 * 1024;

bool SetNonBlocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

}  // namespace

Server::Server(ServerConfig config)
    : config_(std::move(config)), dispatcher_() {}

Server::~Server() { Shutdown(); }

int64_t Server::NowMs() const {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

bool Server::CreateSocket(std::string& error) {
    listen_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        error = std::string("socket() failed: ") + strerror(errno);
        return false;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    // Abstract namespace: sun_path[0] == '\0'.
    if (config_.socket_name.size() + 1 >= sizeof(addr.sun_path)) {
        error = "socket name too long";
        return false;
    }
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, config_.socket_name.c_str(),
           config_.socket_name.size());

    // An abstract socket has no length-dependent path resolution, so the
    // address length excludes the trailing NUL.
    socklen_t addr_len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) +
                                               1 + config_.socket_name.size());

    if (bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), addr_len) < 0) {
        error = std::string("bind() failed: ") + strerror(errno);
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (listen(listen_fd_, 16) < 0) {
        error = std::string("listen() failed: ") + strerror(errno);
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (!SetNonBlocking(listen_fd_)) {
        error = std::string("fcntl(O_NONBLOCK) failed: ") + strerror(errno);
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    return true;
}

bool Server::CreateEpoll(std::string& error) {
    epoll_fd_ = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd_ < 0) {
        error = std::string("epoll_create1() failed: ") + strerror(errno);
        return false;
    }

    struct epoll_event event;
    memset(&event, 0, sizeof(event));
    event.events = EPOLLIN;
    event.data.fd = listen_fd_;
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, listen_fd_, &event) < 0) {
        error = std::string("epoll_ctl(listen) failed: ") + strerror(errno);
        return false;
    }
    return true;
}

bool Server::Start(std::string& error) {
    if (!CreateSocket(error)) {
        return false;
    }
    if (!CreateEpoll(error)) {
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    return true;
}

void Server::AcceptNew() {
    while (true) {
        const int fd = accept4(listen_fd_, nullptr, nullptr,
                               SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            }
            if (errno == EINTR) {
                continue;
            }
            return;
        }

        if (connections_.size() >= config_.max_connections) {
            close(fd);
            continue;
        }

        // Peer credential check. Only root, the manager uid and the daemon's
        // own uid may connect.
        struct ucred cred;
        socklen_t cred_len = sizeof(cred);
        memset(&cred, 0, sizeof(cred));
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) < 0) {
            close(fd);
            continue;
        }

        const uid_t self_uid = getuid();
        const bool allowed = cred.uid == 0 || cred.uid == self_uid ||
                             cred.uid == config_.manager_uid;
        if (!allowed) {
            // Silently drop unauthorized peers: no reply, no diagnostics that
            // could be used to probe the daemon.
            close(fd);
            continue;
        }

        auto connection = std::unique_ptr<Connection>(new Connection());
        connection->fd = fd;
        connection->peer_pid = cred.pid;
        connection->peer_uid = cred.uid;
        connection->last_activity_ms = NowMs();

        struct epoll_event event;
        memset(&event, 0, sizeof(event));
        event.events = EPOLLIN | EPOLLRDHUP;
        event.data.fd = fd;
        if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &event) < 0) {
            close(fd);
            continue;
        }

        connections_[fd] = std::move(connection);
        ++accepted_total_;
        if (event_handler_) event_handler_();
    }
}

void Server::UpdateInterest(int fd, bool want_write) {
    auto it = connections_.find(fd);
    if (it == connections_.end()) {
        return;
    }
    struct epoll_event event;
    memset(&event, 0, sizeof(event));
    event.events = EPOLLIN | EPOLLRDHUP | (want_write ? EPOLLOUT : 0u);
    event.data.fd = fd;
    epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &event);
}

void Server::ReadFrom(Connection& connection) {
    const int connection_fd = connection.fd;
    char buffer[kReadChunk];
    size_t received = 0;
    while (received < 64 * 1024) {
        const ssize_t count = read(connection.fd, buffer, sizeof(buffer));
        if (count > 0) {
            received += static_cast<size_t>(count);
            connection.last_activity_ms = NowMs();

            std::string frame;
            std::string error;

            // Feed the chunk exactly once. The decoder keeps any bytes that do
            // not yet form a complete frame, so the remaining frames are
            // drained with empty feeds instead of re-feeding the same bytes.
            auto status = connection.decoder.Feed(
                buffer, static_cast<size_t>(count), frame, error);

            while (status == core::FrameDecoder::Status::kFrame) {
                ProcessFrame(connection, frame);
                if (connections_.find(connection_fd) == connections_.end()) {
                    return;
                }
                status = connection.decoder.Feed(nullptr, 0, frame, error);
            }

            if (status == core::FrameDecoder::Status::kError) {
                CloseConnection(connection.fd);
                return;
            }
            continue;
        }
        if (count == 0) {
            CloseConnection(connection.fd);
            return;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        CloseConnection(connection.fd);
        return;
    }
}

void Server::ProcessFrame(Connection& connection, const std::string& frame) {
    pkg::Envelope request;
    std::string error;
    if (!core::DecodeEnvelope(frame, request, error)) {
        pkg::Envelope response;
        response.set_protocol_version(core::kProtocolVersion);
        response.set_type(pkg::MSG_UNKNOWN);
        response.set_status(pkg::STATUS_BAD_REQUEST);
        response.set_error_message(error);
        Queue(connection, core::EncodeEnvelope(response));
        return;
    }

    if (!core::IsSupportedVersion(request)) {
        pkg::Envelope response =
            core::MakeResponse(request, request.type(),
                                pkg::STATUS_UNSUPPORTED_VERSION,
                                "unsupported protocol version");
        Queue(connection, core::EncodeEnvelope(response));
        return;
    }

    if (request.type() == pkg::MSG_EVENT_ACK && event_ack_handler_) {
        pkg::EventAck ack;
        if (request.request_id() != 0 || !ack.ParseFromString(request.payload()) || !ack.event_id()) {
            CloseConnection(connection.fd);
        } else event_ack_handler_(ack.event_id());
        return;
    }

    const pkg::Envelope response = dispatcher_.Dispatch(request);
    const std::string encoded = core::EncodeEnvelope(response);
    if (encoded.empty()) {
        CloseConnection(connection.fd);
        return;
    }

    Queue(connection, encoded);
}

bool Server::Queue(Connection& connection, const std::string& encoded) {
    if (encoded.empty() || encoded.size() > config_.max_pending_bytes ||
        connection.pending.size() - connection.pending_offset > config_.max_pending_bytes - encoded.size()) {
        // The client is not draining its socket. Drop it instead of growing
        // the daemon's memory without bound.
        CloseConnection(connection.fd);
        return false;
    }
    connection.pending.erase(0, connection.pending_offset);
    connection.pending_offset = 0;
    connection.pending += encoded;
    UpdateInterest(connection.fd, true);
    return true;
}

void Server::FlushTo(Connection& connection) {
    while (connection.pending_offset < connection.pending.size()) {
        const ssize_t written =
            write(connection.fd, connection.pending.data() + connection.pending_offset,
                  connection.pending.size() - connection.pending_offset);
        if (written > 0) {
            connection.pending_offset += static_cast<size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        }
        CloseConnection(connection.fd);
        return;
    }

    connection.pending.clear();
    connection.pending_offset = 0;
    UpdateInterest(connection.fd, false);
}

void Server::Broadcast(const pkg::Envelope& event) {
    const std::string encoded = core::EncodeEnvelope(event);
    for (auto it = connections_.begin(); it != connections_.end();) {
        Connection& connection = *it->second;
        ++it;
        if (connection.pending.size() - connection.pending_offset + encoded.size() > config_.max_pending_bytes) {
            CloseConnection(connection.fd);
            continue;
        }
        connection.pending.erase(0, connection.pending_offset);
        connection.pending_offset = 0;
        connection.pending += encoded;
        UpdateInterest(connection.fd, true);
    }
}

bool Server::SetEventSource(int fd, std::function<void()> handler, std::string& error) {
    epoll_event event{};
    event.events = EPOLLIN;
    event.data.fd = fd;
    if (fd < 0 || epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &event) < 0) {
        error = "cannot register export event source";
        return false;
    }
    event_source_fd_ = fd;
    event_handler_ = std::move(handler);
    return true;
}

void Server::HandleConnection(int fd, uint32_t events) {
    auto it = connections_.find(fd);
    if (it == connections_.end()) {
        return;
    }

    if ((events & (EPOLLHUP | EPOLLERR)) != 0u) {
        CloseConnection(fd);
        return;
    }

    if ((events & EPOLLIN) != 0u) {
        ReadFrom(*it->second);
        it = connections_.find(fd);
        if (it == connections_.end()) {
            return;
        }
    }

    if ((events & EPOLLOUT) != 0u) {
        FlushTo(*it->second);
    }
}

void Server::CloseConnection(int fd) {
    auto it = connections_.find(fd);
    if (it == connections_.end()) {
        return;
    }
    epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
    close(fd);
    connections_.erase(it);
}

void Server::Run(const std::function<void()>& on_tick) {
    running_ = true;
    struct epoll_event events[kMaxEvents];

    while (!stop_requested_) {
        const int count = epoll_wait(epoll_fd_, events, kMaxEvents, 1000);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        for (int i = 0; i < count; ++i) {
            const int fd = events[i].data.fd;
            const uint32_t mask = events[i].events;
            if (fd == event_source_fd_) {
                if (event_handler_) event_handler_();
                continue;
            }
            if (fd == listen_fd_) {
                AcceptNew();
                continue;
            }
            HandleConnection(fd, mask);
        }


        if (on_tick && !stop_requested_) on_tick();
        // Idle timeout sweep.
        const int64_t now = NowMs();
        const int64_t deadline =
            static_cast<int64_t>(config_.idle_timeout_seconds) * 1000;
        for (auto it = connections_.begin(); it != connections_.end();) {
            if (now - it->second->last_activity_ms > deadline) {
                const int fd = it->first;
                ++it;
                CloseConnection(fd);
                continue;
            }
            ++it;
        }
    }

    running_ = false;
}

void Server::Stop() { stop_requested_ = true; }

void Server::Shutdown() {
    for (auto& entry : connections_) {
        epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, entry.first, nullptr);
        close(entry.first);
    }
    connections_.clear();

    if (listen_fd_ >= 0) {
        close(listen_fd_);
        listen_fd_ = -1;
    }
    if (epoll_fd_ >= 0) {
        close(epoll_fd_);
        epoll_fd_ = -1;
    }
}

}  // namespace posix
}  // namespace yg
