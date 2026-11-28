// SPDX-License-Identifier: Apache-2.0
#include "posix/export_engine.h"
#include "core/protocol.h"
#include "test_harness.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <cstring>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

namespace pkg = yg::storage_isolation::v1;
namespace fs = std::filesystem;
namespace {
bool Wait(const std::function<bool()>& predicate) {
    for (int i = 0; i < 200; ++i) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
}
void Pause() { std::this_thread::sleep_for(std::chrono::milliseconds(400)); }
void Put(const std::string& path, const std::string& data) { std::ofstream(path, std::ios::binary) << data; }
std::string Read(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}
pkg::ExportEngineConfig Config(const std::string& source, const std::string& target) {
    pkg::ExportEngineConfig config;
    config.set_max_queue_events(2);
    config.set_max_watches(32);
    auto* rule = config.add_rules();
    rule->set_package_name("com.example.export");
    rule->set_source_dir(source);
    rule->set_target_dir(target);
    rule->set_backend(pkg::EXPORT_BACKEND_ATOMIC_COPY);
    return config;
}

int Connect(const std::string& name) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path + 1, name.data(), name.size());
    if (connect(fd, reinterpret_cast<sockaddr*>(&address),
        offsetof(sockaddr_un, sun_path) + 1 + name.size()) < 0) { close(fd); return -1; }
    timeval timeout{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    return fd;
}
bool Send(int fd, const std::string& bytes) {
    size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += static_cast<size_t>(n);
    }
    return true;
}
bool Receive(int fd, pkg::Envelope& result) {
    yg::core::FrameDecoder decoder;
    std::string frame, error;
    // One-byte reads keep pushes following a response in the socket.
    char byte;
    while (read(fd, &byte, 1) == 1) {
        const auto status = decoder.Feed(&byte, 1, frame, error);
        if (status == yg::core::FrameDecoder::Status::kFrame) return result.ParseFromString(frame);
        if (status == yg::core::FrameDecoder::Status::kError) break;
    }
    return false;
}
pkg::Envelope Request(int fd, pkg::MsgType type, const std::string& payload = "") {
    static uint64_t id = 0;
    pkg::Envelope request;
    request.set_protocol_version(1);
    request.set_request_id(++id);
    request.set_type(type);
    request.set_payload(payload);
    EXPECT_TRUE(Send(fd, yg::core::EncodeEnvelope(request)));
    pkg::Envelope response;
    while (Receive(fd, response)) {
        if (response.type() == pkg::MSG_EVENT) continue;
        EXPECT_EQ(response.request_id(), id);
        return response;
    }
    EXPECT_TRUE(false);
    return response;
}
}  // namespace

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    const std::string base = "/data/local/tmp/export-test-" + std::to_string(getpid());
    const std::string source = base + "/source", target = base + "/target";
    fs::create_directories(source);
    fs::create_directories(target);
    yg::posix::ExportEngine engine(base + "/state");
    auto config = Config(source, target);
    config.set_log_max_bytes(64);
    config.set_log_max_files(2);
    EXPECT_TRUE(engine.Start(config).ok());
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().active_watches() == 1; }));
    EXPECT_FALSE(engine.Start(config).ok());

    int writer = open((source + "/large").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    EXPECT_TRUE(writer >= 0);
    const std::string half(512 * 1024, 'a');
    EXPECT_EQ(write(writer, half.data(), half.size()), static_cast<ssize_t>(half.size()));
    Pause();
    EXPECT_FALSE(fs::exists(target + "/large"));
    EXPECT_EQ(write(writer, half.data(), half.size()), static_cast<ssize_t>(half.size()));
    close(writer);
    EXPECT_TRUE(Wait([&] { return fs::exists(target + "/large"); }));
    EXPECT_EQ_STR(Read(target + "/large"), half + half);
    writer = open((source + "/large").c_str(), O_WRONLY | O_TRUNC);
    EXPECT_EQ(write(writer, "replacement", 11), 11);
    Pause();
    EXPECT_EQ_STR(Read(target + "/large"), half + half);
    close(writer);
    EXPECT_TRUE(Wait([&] { return Read(target + "/large") == "replacement"; }));

    Put(base + "/incoming", "renamed");
    fs::rename(base + "/incoming", source + "/renamed");
    EXPECT_TRUE(Wait([&] { return Read(target + "/renamed") == "renamed"; }));
    fs::create_directories(source + "/new/deep");
    Put(source + "/new/deep/nested", "nested");
    EXPECT_TRUE(Wait([&] { return Read(target + "/new/deep/nested") == "nested"; }));
    fs::create_directories(base + "/incoming-dir");
    Put(base + "/incoming-dir/ready", "moved directory");
    fs::rename(base + "/incoming-dir", source + "/moved-in");
    EXPECT_TRUE(Wait([&] { return Read(target + "/moved-in/ready") == "moved directory"; }));

    Put(base + "/secret", "secret");
    EXPECT_EQ(symlink((base + "/secret").c_str(), (source + "/link").c_str()), 0);
    fs::create_directories(base + "/outside");
    EXPECT_EQ(symlink((base + "/outside").c_str(), (target + "/escape").c_str()), 0);
    fs::create_directories(source + "/escape");
    Put(source + "/escape/file", "must not escape");
    Pause();
    EXPECT_FALSE(fs::exists(base + "/outside/file"));
    EXPECT_FALSE(fs::exists(target + "/link"));

    fs::remove(source + "/renamed");
    Pause();
    EXPECT_TRUE(fs::exists(target + "/renamed"));
    engine.Stop();
    config.mutable_rules(0)->set_propagate_delete(true);
    EXPECT_TRUE(engine.Start(config).ok());
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().active_watches() >= 4; }));
    Put(source + "/deleted", "delete me");
    EXPECT_TRUE(Wait([&] { return fs::exists(target + "/deleted"); }));
    fs::remove(source + "/deleted");
    EXPECT_TRUE(Wait([&] { return !fs::exists(target + "/deleted"); }));
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().deletes_propagated() > 0; }));

    fs::remove(target + "/escape");
    fs::remove_all(target);
    Put(source + "/recreated", "recreated");
    EXPECT_TRUE(Wait([&] { return Read(target + "/recreated") == "recreated"; }));

    fs::rename(source + "/new", base + "/moved-out");
    Pause();
    Put(base + "/moved-out/deep/outside", "outside source");
    Pause();
    EXPECT_FALSE(fs::exists(target + "/new/deep/outside"));

    // One read batch contains more paths than the bounded queue can retain.
    writer = open((source + "/overflow-open").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    EXPECT_EQ(write(writer, "still writing", 13), 13);
    for (int i = 0; i < 100; ++i) Put(source + "/burst" + std::to_string(i), std::to_string(i));
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().overflow_resyncs() > 0; }));
    EXPECT_TRUE(Wait([&] {
        for (int i = 0; i < 100; ++i) if (Read(target + "/burst" + std::to_string(i)) != std::to_string(i)) return false;
        return true;
    }));
    EXPECT_TRUE(engine.Status().metrics().events_dropped() > 0);
    EXPECT_FALSE(fs::exists(target + "/overflow-open"));
    close(writer);
    EXPECT_TRUE(Wait([&] { return Read(target + "/overflow-open") == "still writing"; }));
    EXPECT_TRUE(engine.Stop().ok());
    EXPECT_FALSE(engine.Status().metrics().running());
    bool no_temporary_files = true;
    for (const auto& entry : fs::recursive_directory_iterator(target)) {
        if (entry.path().filename().string().find(".yg-tmp-") == 0) no_temporary_files = false;
    }
    EXPECT_TRUE(no_temporary_files);

    // Initial scans must not publish files whose writer was already open at start.
    writer = open((source + "/startup-open").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    EXPECT_EQ(write(writer, "open before start", 17), 17);
    config.mutable_rules(0)->set_backend(pkg::EXPORT_BACKEND_AUTO);
    config.set_max_watches(1);
    EXPECT_TRUE(engine.Start(config).ok());
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().watches_skipped() > 0; }));
    EXPECT_EQ(engine.Status().metrics().active_watches(), 1u);
    EXPECT_FALSE(fs::exists(target + "/startup-open"));
    close(writer);
    EXPECT_TRUE(Wait([&] { return Read(target + "/startup-open") == "open before start"; }));
    auto selection = Config(source, target);
    EXPECT_TRUE(engine.StopRules(selection).ok());
    EXPECT_FALSE(engine.Status().metrics().running());
    EXPECT_TRUE(fs::exists(base + "/state/export.log.1"));
    EXPECT_FALSE(fs::exists(base + "/state/export.log.3"));
    for (const auto& entry : fs::directory_iterator(base + "/state")) EXPECT_TRUE(entry.file_size() <= 64);
    config.set_max_watches(32);

    const std::string source2 = base + "/source2", target2 = base + "/target2";
    fs::create_directories(source2);
    auto multiple = config;
    auto* second_rule = multiple.add_rules();
    *second_rule = config.rules(0);
    second_rule->set_source_dir(source2);
    second_rule->set_target_dir(target2);
    EXPECT_TRUE(engine.Start(multiple).ok());
    auto unmatched = Config(base + "/unmatched", target);
    EXPECT_FALSE(engine.StopRules(unmatched).ok());
    EXPECT_TRUE(engine.Status().metrics().running());
    EXPECT_TRUE(engine.StopRules(selection).ok());
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().active_watches() == 1; }));
    Put(source2 + "/retained", "remaining rule");
    EXPECT_TRUE(Wait([&] { return Read(target2 + "/retained") == "remaining rule"; }));
    Put(source + "/stopped", "stopped rule");
    Pause();
    EXPECT_FALSE(fs::exists(target + "/stopped"));
    engine.Stop();

    // Same-filesystem links and cross-filesystem fallback use real filesystems.
    config.mutable_rules(0)->set_backend(pkg::EXPORT_BACKEND_HARD_LINK);
    EXPECT_TRUE(engine.Start(config).ok());
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().active_watches() > 0; }));
    Put(source + "/hard", "linked");
    EXPECT_TRUE(Wait([&] { return Read(target + "/hard") == "linked"; }));
    struct stat a{}, b{};
    EXPECT_EQ(stat((source + "/hard").c_str(), &a), 0);
    EXPECT_EQ(stat((target + "/hard").c_str(), &b), 0);
    EXPECT_EQ(a.st_ino, b.st_ino);
    engine.Stop();

    const std::string shared = "/storage/emulated/0/export-test-" + std::to_string(getpid());
    config.mutable_rules(0)->set_target_dir(shared);
    EXPECT_TRUE(engine.Start(config).ok());
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().active_watches() > 0; }));
    Put(source + "/cross", "fallback");
    EXPECT_TRUE(Wait([&] { return Read(shared + "/cross") == "fallback"; }));
    EXPECT_TRUE(Wait([&] { return engine.Status().metrics().hardlink_fallbacks() > 0; }));
    engine.Stop();
    fs::remove_all(shared);

    // Symlinked roots are rejected before any file is exported.
    config = Config(base + "/alias", target);
    symlink(source.c_str(), (base + "/alias").c_str());
    EXPECT_FALSE(engine.Start(config).ok());
    EXPECT_FALSE(engine.Start(Config(base, target2)).ok());

    if (argc > 1) {
        const std::string socket_name = "export-test-" + std::to_string(getpid());
        const std::string daemon_root = base + "/daemon";
        const pid_t child = fork();
        if (child == 0) {
            execl(argv[1], argv[1], "--socket", socket_name.c_str(), "--data-root", daemon_root.c_str(), nullptr);
            _exit(127);
        }
        EXPECT_TRUE(child > 0);
        if (child < 0) return 1;
        int fd = -1;
        EXPECT_TRUE(Wait([&] { fd = Connect(socket_name); return fd >= 0; }));
        if (fd >= 0) {
            const std::string socket_source = base + "/socket-source";
            const std::string socket_target = base + "/socket-target";
            fs::create_directories(socket_source);
            config = Config(socket_source, socket_target);
            auto response = Request(fd, pkg::MSG_EXPORT_START, config.SerializeAsString());
            EXPECT_EQ(response.status(), pkg::STATUS_OK);
            response = Request(fd, pkg::MSG_EXPORT_START, config.SerializeAsString());
            EXPECT_EQ(response.status(), pkg::STATUS_BAD_REQUEST);
            Pause();
            Put(socket_source + "/socket", "socket");
            EXPECT_TRUE(Wait([&] { return Read(socket_target + "/socket") == "socket"; }));
            bool got_event = false;
            pkg::Envelope push;
            while (Receive(fd, push)) {
                pkg::Event event;
                if (push.type() == pkg::MSG_EVENT && event.ParseFromString(push.payload()) &&
                    event.detail() == socket_target + "/socket") { got_event = true; break; }
            }
            EXPECT_TRUE(got_event);
            pkg::Event received;
            EXPECT_TRUE(received.ParseFromString(push.payload()));
            close(fd);
            fd = Connect(socket_name);
            EXPECT_TRUE(fd >= 0);
            EXPECT_TRUE(Receive(fd, push));
            pkg::Event replay;
            EXPECT_TRUE(replay.ParseFromString(push.payload()));
            EXPECT_EQ(replay.event_id(), received.event_id());
            pkg::Envelope ack;
            ack.set_protocol_version(1);
            ack.set_type(pkg::MSG_EVENT_ACK);
            pkg::EventAck payload;
            payload.set_event_id(received.event_id());
            ack.set_payload(payload.SerializeAsString());
            EXPECT_TRUE(Send(fd, yg::core::EncodeEnvelope(ack)));
            response = Request(fd, pkg::MSG_GET_STATUS);
            pkg::ServiceStatus service_status;
            EXPECT_TRUE(service_status.ParseFromString(response.payload()));
            EXPECT_EQ(service_status.events_pending(), 0u);
            response = Request(fd, pkg::MSG_EXPORT_STATUS);
            pkg::ExportControlReply status;
            EXPECT_TRUE(status.ParseFromString(response.payload()));
            EXPECT_TRUE(status.metrics().running());
            response = Request(fd, pkg::MSG_EXPORT_STOP);
            EXPECT_EQ(response.status(), pkg::STATUS_OK);
            response = Request(fd, pkg::MSG_EXPORT_START, std::string("\xff", 1));
            EXPECT_EQ(response.status(), pkg::STATUS_BAD_REQUEST);
            ack.set_request_id(1);
            EXPECT_TRUE(Send(fd, yg::core::EncodeEnvelope(ack)));
            char byte;
            EXPECT_EQ(read(fd, &byte, 1), 0);
            close(fd);
        }
        kill(child, SIGTERM);
        int status = 0;
        waitpid(child, &status, 0);
        EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    fs::remove_all(base);
    std::printf("%d checks, %d failures\n", yg::tests::check_count(), yg::tests::failure_count());
    return yg::tests::failure_count() ? 1 : 0;
}
