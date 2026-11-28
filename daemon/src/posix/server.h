// SPDX-License-Identifier: Apache-2.0
//
// Linux server that hosts the daemon IPC endpoint.
//
// Design notes:
//  * The listening socket lives in the abstract namespace so it needs no
//    filesystem permission and vanishes when the daemon exits.
//  * Every accepted connection is checked with SO_PEERCRED. Only uid 0
//    (root) and the configured manager uid may talk to the daemon.
//  * The event loop is epoll driven; there is no polling thread.
//  * Each connection has an idle timeout so a stuck client cannot pin memory.
#ifndef YG_POSIX_SERVER_H
#define YG_POSIX_SERVER_H

#include <sys/types.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "core/dispatcher.h"
#include "core/framing.h"

namespace yg {
namespace posix {

struct ServerConfig {
    // Abstract socket name, without the leading NUL.
    std::string socket_name = core::kSocketName;
    // uid allowed to connect in addition to root and to the peer itself.
    uid_t manager_uid = 0;
    // Idle timeout for a connection without any traffic.
    int idle_timeout_seconds = 300;
    // Maximum number of simultaneous connections.
    size_t max_connections = 32;
    // Maximum size of the pending write buffer per connection.
    size_t max_pending_bytes = 1u << 20;
};

class Server {
public:
    explicit Server(ServerConfig config);
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Access to the dispatcher so the caller can register handlers.
    core::Dispatcher& dispatcher() { return dispatcher_; }

    // Creates the listening socket and the epoll instance.
    //
    // Returns false and fills `error` on failure.
    bool Start(std::string& error);

    // Runs the event loop until Stop() is called or a fatal error occurs.
    void Run(const std::function<void()>& on_tick = {});

    // Asks the loop to exit. Safe to call from a signal handler.
    void Stop();

    // Releases the listening socket and every connection.
    void Shutdown();

    // Number of currently connected clients.
    size_t connection_count() const { return connections_.size(); }

    // Total number of accepted connections since Start().
    uint64_t accepted_total() const { return accepted_total_; }

    // Both methods run on the server thread, never on a filesystem worker.
    bool SetEventSource(int fd, std::function<void()> handler, std::string& error);
    void SetEventAckHandler(std::function<void(uint64_t)> handler) { event_ack_handler_ = std::move(handler); }
    void Broadcast(const yg::storage_isolation::v1::Envelope& event);

private:
    struct Connection {
        int fd = -1;
        pid_t peer_pid = 0;
        uid_t peer_uid = 0;
        core::FrameDecoder decoder;
        std::string pending;
        size_t pending_offset = 0;
        int64_t last_activity_ms = 0;
    };

    using ConnectionPtr = std::unique_ptr<Connection>;

    bool CreateSocket(std::string& error);
    bool CreateEpoll(std::string& error);
    void AcceptNew();
    void HandleConnection(int fd, uint32_t events);
    void ReadFrom(Connection& connection);
    bool Queue(Connection& connection, const std::string& encoded);
    void FlushTo(Connection& connection);
    void CloseConnection(int fd);
    void ProcessFrame(Connection& connection, const std::string& frame);
    void UpdateInterest(int fd, bool want_write);
    int64_t NowMs() const;

    ServerConfig config_;
    core::Dispatcher dispatcher_;
    int event_source_fd_ = -1;
    std::function<void()> event_handler_;
    std::function<void(uint64_t)> event_ack_handler_;
    int listen_fd_ = -1;
    int epoll_fd_ = -1;
    std::unordered_map<int, ConnectionPtr> connections_;
    uint64_t accepted_total_ = 0;
    bool running_ = false;
    volatile bool stop_requested_ = false;
};

}  // namespace posix
}  // namespace yg

#endif  // YG_POSIX_SERVER_H
