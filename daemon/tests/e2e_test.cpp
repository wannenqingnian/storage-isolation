// SPDX-License-Identifier: Apache-2.0
//
// End to end test for the daemon control channel.
//
// The test forks a child process that runs the real epoll server on a unique
// abstract socket, then connects to it from the parent and performs the
// three step-1 requests (HELLO, PING, GET_STATUS) over a real AF_UNIX
// socket. Everything below the client: framing, socket handling, peer
// credential checks, protobuf encoding and the dispatcher is exercised.
//
// This binary is meant to run on an Android device or emulator.
//
//   adb push daemon_e2e /data/local/tmp/
//   adb shell chmod 755 /data/local/tmp/daemon_e2e
//   adb shell /data/local/tmp/daemon_e2e
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cerrno>
#include <cstring>
#include <string>

#include "core/dispatcher.h"
#include "core/framing.h"
#include "core/protocol.h"
#include "posix/server.h"

namespace pkg = yg::storage_isolation::v1;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", what);
    }
}

// ---------------------------------------------------------------------------
// Server side, runs in the child process
// ---------------------------------------------------------------------------

void RunServer(const char* socket_name, int ready_fd) {
    yg::posix::ServerConfig config;
    config.socket_name = socket_name;
    config.manager_uid = getuid();
    config.max_pending_bytes = 1024;

    yg::posix::Server server(config);

    server.dispatcher().Register(
        pkg::MSG_HELLO,
        [](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            pkg::HelloRequest hello;
            if (!request.payload().empty() && !hello.ParseFromString(request.payload())) {
                out = yg::core::MakeResponse(request, pkg::MSG_HELLO_ACK,
                                              pkg::STATUS_BAD_REQUEST, "bad hello");
                return true;
            }
            pkg::HelloAck ack;
            ack.set_protocol_version(yg::core::kProtocolVersion);
            ack.set_daemon_version("e2e");
            ack.set_authorized(true);
            out = yg::core::MakeResponse(request, pkg::MSG_HELLO_ACK, pkg::STATUS_OK, ack);
            return true;
        });

    server.dispatcher().Register(
        pkg::MSG_PING,
        [](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            pkg::Ping ping;
            if (!request.payload().empty() && !ping.ParseFromString(request.payload())) {
                out = yg::core::MakeResponse(request, pkg::MSG_PONG,
                                              pkg::STATUS_BAD_REQUEST, "bad ping");
                return true;
            }
            pkg::Pong pong;
            pong.set_client_time_ms(ping.client_time_ms());
            pong.set_daemon_time_ms(ping.client_time_ms() + 1);
            out = yg::core::MakeResponse(request, pkg::MSG_PONG, pkg::STATUS_OK, pong);
            return true;
        });

    server.dispatcher().Register(
        pkg::MSG_GET_STATUS,
        [&server](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            pkg::ServiceStatus status;
            status.set_daemon_version("e2e");
            status.set_uptime_ms(0);
            status.set_active_connections(
                static_cast<uint32_t>(server.connection_count()));
            out = yg::core::MakeResponse(request, pkg::MSG_STATUS, pkg::STATUS_OK, status);
            return true;
        });

    std::string error;
    if (!server.Start(error)) {
        std::printf("child: server failed to start: %s\n", error.c_str());
        _exit(2);
    }

    // Tell the parent that the socket is ready.
    const char ready = 'R';
    if (write(ready_fd, &ready, 1) != 1) {
        _exit(2);
    }
    close(ready_fd);

    server.Run();
    server.Shutdown();
    _exit(0);
}

// ---------------------------------------------------------------------------
// Client side
// ---------------------------------------------------------------------------

int ConnectTo(const char* socket_name) {
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    std::strncpy(addr.sun_path + 1, socket_name, sizeof(addr.sun_path) - 2);

    socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) +
                                           1 + std::strlen(socket_name));
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

// Client connection that keeps one decoder for its whole lifetime, so frames
// that arrive coalesced in a single read are not lost.
class Client {
public:
    explicit Client(int fd) : fd_(fd) {}

    bool Send(const pkg::Envelope& envelope) {
        const std::string frame = yg::core::EncodeFrame(envelope.SerializeAsString());
        size_t written = 0;
        while (written < frame.size()) {
            const ssize_t n = write(fd_, frame.data() + written, frame.size() - written);
            if (n <= 0) {
                return false;
            }
            written += static_cast<size_t>(n);
        }
        return true;
    }

    bool Receive(pkg::Envelope& out) {
        char chunk[4096];
        while (true) {
            std::string payload;
            std::string error;
            auto status = decoder_.Feed(nullptr, 0, payload, error);
            if (status == yg::core::FrameDecoder::Status::kFrame) {
                return out.ParseFromString(payload);
            }
            if (status == yg::core::FrameDecoder::Status::kError) {
                return false;
            }

            const ssize_t n = read(fd_, chunk, sizeof(chunk));
            if (n <= 0) {
                return false;
            }
            status = decoder_.Feed(chunk, static_cast<size_t>(n), payload, error);
            if (status == yg::core::FrameDecoder::Status::kFrame) {
                return out.ParseFromString(payload);
            }
            if (status == yg::core::FrameDecoder::Status::kError) {
                return false;
            }
        }
    }

    pkg::Envelope Request(pkg::MsgType type, const std::string& payload,
                          uint64_t request_id) {
        pkg::Envelope request;
        request.set_protocol_version(yg::core::kProtocolVersion);
        request.set_request_id(request_id);
        request.set_type(type);
        if (!payload.empty()) {
            request.set_payload(payload);
        }
        if (!Send(request)) {
            return pkg::Envelope();
        }
        pkg::Envelope response;
        if (!Receive(response)) {
            return pkg::Envelope();
        }
        return response;
    }

    int fd() const { return fd_; }

private:
    int fd_;
    yg::core::FrameDecoder decoder_;
};

void RunClient(const char* socket_name) {
    // Wait for the child to create the socket.
    int fd = -1;
    for (int attempt = 0; attempt < 100; ++attempt) {
        fd = ConnectTo(socket_name);
        if (fd >= 0) {
            break;
        }
        usleep(50 * 1000);
    }
    if (fd < 0) {
        std::printf("FAIL cannot connect to @%s\n", socket_name);
        ++g_failures;
        return;
    }
    Check(true, "connect");

    // --- HELLO -------------------------------------------------------------
    pkg::HelloRequest hello;
    hello.set_client_name("e2e-client");
    hello.set_client_version("1");
    hello.set_min_protocol_version(yg::core::kProtocolVersion);

    Client client(fd);
    pkg::Envelope response = client.Request(pkg::MSG_HELLO, hello.SerializeAsString(), 1);
    Check(response.type() == pkg::MSG_HELLO_ACK, "hello type");
    Check(response.status() == pkg::STATUS_OK, "hello status");
    Check(response.request_id() == 1, "hello request id");
    pkg::HelloAck ack;
    Check(ack.ParseFromString(response.payload()), "hello payload parses");
    Check(ack.protocol_version() == yg::core::kProtocolVersion, "hello version");
    Check(ack.authorized(), "hello authorized");

    // --- PING --------------------------------------------------------------
    pkg::Ping ping;
    ping.set_client_time_ms(1234567890);
    response = client.Request(pkg::MSG_PING, ping.SerializeAsString(), 2);
    Check(response.type() == pkg::MSG_PONG, "ping type");
    Check(response.status() == pkg::STATUS_OK, "ping status");
    Check(response.request_id() == 2, "ping request id");
    pkg::Pong pong;
    Check(pong.ParseFromString(response.payload()), "pong payload parses");
    Check(pong.client_time_ms() == 1234567890, "pong echoes client time");

    // --- GET_STATUS --------------------------------------------------------
    response = client.Request(pkg::MSG_GET_STATUS, std::string(), 3);
    Check(response.type() == pkg::MSG_STATUS, "status type");
    Check(response.status() == pkg::STATUS_OK, "status status");
    pkg::ServiceStatus status;
    Check(status.ParseFromString(response.payload()), "status payload parses");
    Check(status.daemon_version() == "e2e", "status daemon version");
    Check(status.active_connections() >= 1, "status connection count");

    // --- error paths -------------------------------------------------------
    // Unknown type must be rejected.
    response = client.Request(pkg::MSG_LIST_POLICIES, std::string(), 4);
    Check(response.status() == pkg::STATUS_BAD_REQUEST, "unknown type rejected");

    // Wrong protocol version must be rejected.
    {
        pkg::Envelope bad;
        bad.set_protocol_version(999);
        bad.set_request_id(5);
        bad.set_type(pkg::MSG_PING);
        Check(client.Send(bad), "send bad version");
        pkg::Envelope reply;
        Check(client.Receive(reply), "bad version reply parses");
        Check(reply.status() == pkg::STATUS_UNSUPPORTED_VERSION, "bad version rejected");
    }

    // A pipelined pair of requests must both be answered in order.
    {
        pkg::Envelope first;
        first.set_protocol_version(yg::core::kProtocolVersion);
        first.set_request_id(10);
        first.set_type(pkg::MSG_GET_STATUS);
        pkg::Envelope second = first;
        second.set_request_id(11);

        const std::string payload = first.SerializeAsString() +
                                    second.SerializeAsString();
        std::string frame = yg::core::EncodeFrame(first.SerializeAsString());
        frame += yg::core::EncodeFrame(second.SerializeAsString());
        Check(write(fd, frame.data(), frame.size()) ==
                  static_cast<ssize_t>(frame.size()),
              "pipelined write");

        pkg::Envelope reply_a;
        pkg::Envelope reply_b;
        Check(client.Receive(reply_a), "pipeline reply a");
        Check(client.Receive(reply_b), "pipeline reply b");
        Check(reply_a.request_id() == 10, "pipeline order a");
        Check(reply_b.request_id() == 11, "pipeline order b");
    }

    close(fd);
}

}  // namespace

int main() {
    signal(SIGPIPE, SIG_IGN);

    char socket_name[64];
    std::snprintf(socket_name, sizeof(socket_name), "yg_e2e_%d", static_cast<int>(getpid()));

    // Readiness pipe: the child writes one byte once the socket exists.
    int ready_pipe[2];
    if (pipe(ready_pipe) != 0) {
        std::printf("FAIL pipe\n");
        return 1;
    }

    const pid_t child = fork();
    if (child == 0) {
        close(ready_pipe[0]);
        RunServer(socket_name, ready_pipe[1]);
        _exit(0);
    }
    if (child < 0) {
        std::printf("FAIL fork\n");
        return 1;
    }

    close(ready_pipe[1]);
    char ready = 0;
    if (read(ready_pipe[0], &ready, 1) != 1) {
        std::printf("FAIL child did not signal readiness\n");
        kill(child, SIGKILL);
        return 1;
    }
    close(ready_pipe[0]);

    RunClient(socket_name);
    for (bool malformed : {true, false}) {
        const int flood = ConnectTo(socket_name);
        Check(flood >= 0, "connect bounded error-reply client");
        timeval timeout{2, 0};
        setsockopt(flood, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        pkg::Envelope bad; bad.set_protocol_version(999); bad.set_type(pkg::MSG_PING);
        const auto frame = malformed ? yg::core::EncodeFrame(std::string(1, static_cast<char>(0x80))) : yg::core::EncodeFrame(bad.SerializeAsString());
        std::string batch;
        for (int i = 0; i < 200; ++i) batch += frame;
        Check(send(flood, batch.data(), batch.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(batch.size()), "send error-reply flood");
        char buffer[4096]; ssize_t n; size_t total = 0;
        while ((n = recv(flood, buffer, sizeof(buffer), 0)) > 0 && total < 16384) total += n;
        Check(n == 0 || (n < 0 && errno == ECONNRESET), "overflowing error client disconnected");
        Check(total <= 1024, "error replies remain bounded");
        close(flood);
    }
    RunClient(socket_name);

    kill(child, SIGTERM);
    int wait_status = 0;
    waitpid(child, &wait_status, 0);

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    std::printf("%s\n", g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}

