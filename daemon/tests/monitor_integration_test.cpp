// SPDX-License-Identifier: Apache-2.0
#include "posix/monitor_service.h"
#include "core/protocol.h"
#include "test_harness.h"
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

namespace fs = std::filesystem;
namespace pkg = yg::storage_isolation::v1;
namespace {
bool Wait(const std::function<bool()>& predicate) {
    for (int i = 0; i < 200; ++i) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
}
void Put(const std::string& path) { std::ofstream(path) << "monitor test"; }
bool Has(yg::posix::MonitorService& monitor, const std::string& path, pkg::MonitorKind kind, int pid = -1) {
    pkg::MonitorReadRequest request;
    request.set_limit(128);
    while (true) {
        const auto reply = monitor.Read(request);
        for (const auto& record : reply.records()) {
            if (record.path() == path && record.kind() == kind && (pid < 0 || record.pid() == pid)) return true;
        }
        if (reply.records_size() < 128) return false;
        request.set_after_sequence(reply.next_sequence());
    }
}
int Connect(const std::string& name) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path + 1, name.data(), name.size());
    if (connect(fd, reinterpret_cast<sockaddr*>(&address), offsetof(sockaddr_un, sun_path) + 1 + name.size()) < 0) {
        close(fd);
        return -1;
    }
    timeval timeout{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    return fd;
}
pkg::Envelope Request(int fd, pkg::MsgType type, const std::string& payload = "") {
    static uint64_t id = 0;
    pkg::Envelope request;
    request.set_protocol_version(1);
    request.set_request_id(++id);
    request.set_type(type);
    request.set_payload(payload);
    const std::string bytes = yg::core::EncodeEnvelope(request);
    EXPECT_EQ(write(fd, bytes.data(), bytes.size()), static_cast<ssize_t>(bytes.size()));
    yg::core::FrameDecoder decoder;
    char byte;
    std::string frame, error;
    pkg::Envelope response;
    while (read(fd, &byte, 1) == 1) {
        if (decoder.Feed(&byte, 1, frame, error) == yg::core::FrameDecoder::Status::kFrame) {
            EXPECT_TRUE(response.ParseFromString(frame));
            EXPECT_EQ(response.request_id(), id);
            return response;
        }
    }
    EXPECT_TRUE(false);
    return response;
}
}  // namespace

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    const std::string base = "/data/local/tmp/monitor-test-" + std::to_string(getpid());
    const std::string root = base + "/root";
    fs::create_directories(root + "/existing/deep");
    yg::posix::MonitorService monitor;
    pkg::MonitorConfig config;
    config.add_roots(root);
    config.set_backend(pkg::MONITOR_BACKEND_INOTIFY);
    config.set_max_events(1024);
    EXPECT_TRUE(monitor.Start(config).ok());
    EXPECT_EQ(monitor.Status().metrics().active_watches(), 3u);
    EXPECT_FALSE(monitor.Start(config).ok());
    Put(root + "/file");
    EXPECT_TRUE(Wait([&] { return Has(monitor, root + "/file", pkg::MONITOR_CLOSE_WRITE); }));
    EXPECT_TRUE(Has(monitor, root + "/file", pkg::MONITOR_CREATE));
    EXPECT_TRUE(Has(monitor, root + "/file", pkg::MONITOR_OPEN));
    char data[32];
    const int reader = open((root + "/file").c_str(), O_RDONLY);
    EXPECT_TRUE(read(reader, data, sizeof(data)) > 0);
    close(reader);
    EXPECT_TRUE(Wait([&] { return Has(monitor, root + "/file", pkg::MONITOR_ACCESS); }));
    fs::rename(root + "/file", root + "/renamed");
    EXPECT_TRUE(Wait([&] { return Has(monitor, root + "/renamed", pkg::MONITOR_MOVED_TO); }));
    pkg::MonitorReadRequest read;
    read.set_limit(128);
    auto records = monitor.Read(read);
    uint32_t from = 0, to = 0;
    for (const auto& record : records.records()) {
        EXPECT_EQ(record.pid(), 0);
        EXPECT_EQ(record.uid(), -1);
        EXPECT_FALSE(record.attribution_verified());
        if (record.kind() == pkg::MONITOR_MOVED_FROM) from = record.move_cookie();
        if (record.kind() == pkg::MONITOR_MOVED_TO) to = record.move_cookie();
    }
    EXPECT_TRUE(from != 0 && from == to);
    fs::remove(root + "/renamed");
    EXPECT_TRUE(Wait([&] { return Has(monitor, root + "/renamed", pkg::MONITOR_DELETE); }));
    fs::create_directories(root + "/new");
    EXPECT_TRUE(Wait([&] { return monitor.Status().metrics().active_watches() == 4; }));
    Put(root + "/new/nested");
    EXPECT_TRUE(Wait([&] { return Has(monitor, root + "/new/nested", pkg::MONITOR_CLOSE_WRITE); }));
    fs::create_directories(base + "/outside");
    symlink((base + "/outside").c_str(), (root + "/link").c_str());
    Put(base + "/outside/secret");
    EXPECT_FALSE(Has(monitor, root + "/link/secret", pkg::MONITOR_CREATE));
    fs::rename(root + "/new", base + "/moved");
    EXPECT_TRUE(Wait([&] { return monitor.Status().metrics().active_watches() == 3; }));
    Put(base + "/moved/outside");
    EXPECT_FALSE(Has(monitor, root + "/new/outside", pkg::MONITOR_CREATE));
    monitor.Stop();
    EXPECT_FALSE(monitor.Status().metrics().running());
    EXPECT_TRUE(monitor.Stop().ok());
    const auto store = base + "/history-state";
    fs::create_directories(store);
    {
        yg::posix::MonitorService persisted(store);
        EXPECT_TRUE(persisted.Start(config).ok());
        Put(root + "/persisted-record");
        EXPECT_TRUE(Wait([&] { return Has(persisted, root + "/persisted-record", pkg::MONITOR_CLOSE_WRITE); }));
        EXPECT_TRUE(persisted.Stop().ok());
    }
    {
        yg::posix::MonitorService restored(store);
        pkg::MonitorReadRequest query;
        query.set_path_keyword("persisted-record");
        EXPECT_TRUE(restored.Query(query).records_size() > 0);
        struct stat saved{};
        EXPECT_EQ(stat((store + "/monitor-history.pb").c_str(), &saved), 0);
        EXPECT_EQ(saved.st_mode & 0777, 0600u);
        EXPECT_TRUE(restored.Clear().ok());
        EXPECT_EQ(restored.Query(query).records_size(), 0);
    }
    {
        yg::posix::MonitorService cleared(store);
        pkg::MonitorReadRequest query;
        EXPECT_EQ(cleared.Query(query).records_size(), 0);
    }
    config.set_max_events(4);
    config.set_max_watches(1);
    EXPECT_TRUE(monitor.Start(config).ok());
    EXPECT_EQ(monitor.Status().metrics().active_watches(), 1u);
    EXPECT_TRUE(monitor.Status().metrics().watches_skipped() > 0);
    read.set_after_sequence(monitor.Read(pkg::MonitorReadRequest()).next_sequence());
    for (int i = 0; i < 20; ++i) Put(root + "/burst" + std::to_string(i));
    EXPECT_TRUE(Wait([&] { return monitor.Status().metrics().records_evicted() > 0; }));
    records = monitor.Read(read);
    EXPECT_TRUE(records.gap());
    EXPECT_TRUE(records.records_size() <= 4);
    monitor.Stop();
    config.set_max_events(1024);
    config.set_max_watches(32);
    EXPECT_TRUE(monitor.Start(config).ok());
    fs::rename(root, base + "/old-root");
    EXPECT_TRUE(Wait([&] { return Has(monitor, root, pkg::MONITOR_ROOT_LOST); }));
    fs::create_directories(root);
    EXPECT_TRUE(Wait([&] { return monitor.Status().metrics().active_watches() == 1; }));
    Put(root + "/recovered");
    EXPECT_TRUE(Wait([&] { return Has(monitor, root + "/recovered", pkg::MONITOR_CLOSE_WRITE); }));
    monitor.Stop();

    config.set_backend(pkg::MONITOR_BACKEND_AUTO);
    auto started = monitor.Start(config);
    EXPECT_TRUE(started.ok());
    std::printf("AUTO backend=%d fallback=%s\n", started.metrics().backend(), started.metrics().fallback_reason().c_str());
    if (started.metrics().backend() == pkg::MONITOR_BACKEND_FANOTIFY) {
        const std::string actor_path = root + "/actor";
        const pid_t actor = fork();
        if (actor == 0) {
            const int fd = open(actor_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) { write(fd, "actor", 5); close(fd); }
            sleep(2);
            _exit(fd < 0 ? 1 : 0);
        }
        EXPECT_TRUE(actor > 0);
        if (actor > 0) {
            EXPECT_TRUE(Wait([&] { return Has(monitor, actor_path, pkg::MONITOR_CLOSE_WRITE, actor); }));
            int status;
            waitpid(actor, &status, 0);
            EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
    } else EXPECT_FALSE(started.metrics().fallback_reason().empty());
    monitor.Stop();

    // Drop capabilities to deterministically test AUTO fallback and explicit failure.
    const pid_t unprivileged = fork();
    if (unprivileged == 0) {
        if (setgid(2000) < 0 || setuid(2000) < 0) _exit(2);
        config.set_roots(0, "/system");
        config.set_max_watches(1);
        yg::posix::MonitorService fallback;
        auto reply = fallback.Start(config);
        if (!reply.ok() || reply.metrics().backend() != pkg::MONITOR_BACKEND_INOTIFY || reply.metrics().fallback_reason().empty()) {
            fprintf(stderr, "fallback child: %s / %s\n", reply.error().c_str(), reply.metrics().last_error().c_str());
            _exit(3);
        }
        fallback.Stop();
        config.set_backend(pkg::MONITOR_BACKEND_FANOTIFY);
        reply = fallback.Start(config);
        _exit(!reply.ok() && !reply.error().empty() ? 0 : 4);
    }
    EXPECT_TRUE(unprivileged > 0);
    if (unprivileged > 0) {
        int status;
        waitpid(unprivileged, &status, 0);
        EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    auto alias = config;
    alias.set_roots(0, base + "/alias");
    symlink(root.c_str(), (base + "/alias").c_str());
    EXPECT_FALSE(monitor.Start(alias).ok());

    if (argc > 1) {
        const std::string socket = "monitor-test-" + std::to_string(getpid());
        const std::string state = base + "/state";
        const pid_t child = fork();
        if (child == 0) { execl(argv[1], argv[1], "--socket", socket.c_str(), "--data-root", state.c_str(), nullptr); _exit(127); }
        EXPECT_TRUE(child > 0);
        if (child > 0) {
            int fd = -1;
            EXPECT_TRUE(Wait([&] { fd = Connect(socket); return fd >= 0; }));
            if (fd >= 0) {
                config.set_backend(pkg::MONITOR_BACKEND_INOTIFY);
                auto response = Request(fd, pkg::MSG_MONITOR_START, config.SerializeAsString());
                EXPECT_EQ(response.status(), pkg::STATUS_OK);
                Put(root + "/socket");
                EXPECT_TRUE(Wait([&] {
                    auto events = Request(fd, pkg::MSG_MONITOR_EVENTS);
                    pkg::MonitorReadReply reply;
                    if (!reply.ParseFromString(events.payload())) return false;
                    for (const auto& record : reply.records()) if (record.path() == root + "/socket") return true;
                    return false;
                }));
                response = Request(fd, pkg::MSG_MONITOR_STATUS);
                pkg::MonitorControlReply status;
                EXPECT_TRUE(status.ParseFromString(response.payload()));
                EXPECT_TRUE(status.metrics().running());
                pkg::MonitorReadRequest query;
                query.set_path_keyword("/socket");
                query.set_limit(1);
                response = Request(fd, pkg::MSG_MONITOR_HISTORY, query.SerializeAsString());
                EXPECT_EQ(response.status(), pkg::STATUS_OK);
                pkg::MonitorReadReply filtered;
                EXPECT_TRUE(filtered.ParseFromString(response.payload()));
                EXPECT_EQ(filtered.records_size(), 1);
                EXPECT_EQ(filtered.records(0).path(), root + "/socket");
                query.set_package_mode(3);
                response = Request(fd, pkg::MSG_MONITOR_HISTORY, query.SerializeAsString());
                EXPECT_EQ(response.status(), pkg::STATUS_BAD_REQUEST);
                response = Request(fd, pkg::MSG_MONITOR_CLEAR);
                EXPECT_EQ(response.status(), pkg::STATUS_OK);
                response = Request(fd, pkg::MSG_MONITOR_HISTORY);
                EXPECT_TRUE(filtered.ParseFromString(response.payload()));
                EXPECT_EQ(filtered.records_size(), 0);
                response = Request(fd, pkg::MSG_MONITOR_START, std::string("\xff", 1));
                EXPECT_EQ(response.status(), pkg::STATUS_BAD_REQUEST);
                response = Request(fd, pkg::MSG_MONITOR_EVENTS, std::string("\xff", 1));
                EXPECT_EQ(response.status(), pkg::STATUS_BAD_REQUEST);
                response = Request(fd, pkg::MSG_MONITOR_STOP);
                EXPECT_EQ(response.status(), pkg::STATUS_OK);
                close(fd);
            }
            kill(child, SIGTERM);
            int status;
            waitpid(child, &status, 0);
            EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
    }
    fs::remove_all(base);
    std::printf("%d checks, %d failures\n", yg::tests::check_count(), yg::tests::failure_count());
    return yg::tests::failure_count() ? 1 : 0;
}
