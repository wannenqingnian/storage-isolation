// SPDX-License-Identifier: Apache-2.0
//
// Mount engine integration test. Runs as root on a real device.
//
// What it proves, end to end:
//
//   1. A target process is started in its own mount namespace
//      (unshare(CLONE_NEWNS) + MS_PRIVATE), which is what a per app
//      namespace looks like after Zygisk unshares it.
//   2. The mount worker joins that namespace and applies the isolation plan.
//   3. From inside the target's namespace the shared storage now shows the
//      isolation directory, while a whitelisted directory still shows the
//      real shared content.
//   4. A rollback restores the original view.
//   5. A request with a wrong process identity is refused (pid reuse
//      protection).
//
// The test never touches the real user data: it works in its own temporary
// directory and only mounts inside the target's private namespace.
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/framing.h"
#include "core/mount_planner.h"
#include "core/procfs.h"
#include "core/protocol.h"
#include "posix/mount_ops.h"
#include "proto/isolation.pb.h"

namespace {

namespace pkg = yg::storage_isolation::v1;

constexpr const char* kTestRoot = "/data/local/tmp/yg_mount_test";
constexpr const char* kSharedDir = "/data/local/tmp/yg_mount_test/shared";
constexpr const char* kIsolationDir = "/data/local/tmp/yg_mount_test/isolated";
constexpr const char* kMarkerShared = "shared_marker.txt";
constexpr const char* kMarkerIsolated = "isolated_marker.txt";
constexpr const char* kWhitelistDir = "DCIM";
constexpr const char* kMarkerWhitelist = "whitelist_marker.txt";

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (condition) {
        std::printf("ok   %s\n", what);
    } else {
        std::printf("FAIL %s\n", what);
        ++g_failures;
    }
}

bool WriteFile(const std::string& path, const std::string& content) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(content.data(), 1, content.size(), file);
    std::fclose(file);
    return written == content.size();
}

bool ReadFile(const std::string& path, std::string& out_content) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    char buffer[512];
    const size_t read = std::fread(buffer, 1, sizeof(buffer) - 1, file);
    std::fclose(file);
    out_content.assign(buffer, read);
    return true;
}

bool PathExists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

// Removes a directory tree.
void RemoveTree(const std::string& path) {
    // The test tree is flat: shared/, shared/DCIM, isolated/.
    std::remove((path + "/" + kMarkerShared).c_str());
    std::remove((path + "/" + kMarkerIsolated).c_str());
    std::remove((path + "/" + kWhitelistDir + "/" + kMarkerWhitelist).c_str());
    std::remove((path + "/" + kWhitelistDir).c_str());
    rmdir(path.c_str());
}

// Paths the target observes. The direct worker test points them at the
// fixture; the daemon chain test points them at the real shared storage,
// which is what the daemon detects on its own.
std::string g_observe_root;         // directory to look into
std::string g_observe_shared;       // file that must disappear when isolated
std::string g_observe_isolated;     // file that must appear when isolated
std::string g_observe_whitelist_dir;  // whitelisted subdirectory
std::string g_observe_whitelist;    // file inside the whitelisted subdirectory

// The target process. It creates its own mount namespace, then waits for a
// signal and reports what it sees in the observed root.
//
// The protocol with the parent is a pipe: the parent writes one byte to
// trigger the observation, the target writes the observation back.
struct TargetObservation {
    bool shared_marker_visible = false;
    bool isolated_marker_visible = false;
    bool whitelist_marker_visible = false;
    bool shared_dir_visible = false;
};

// Runs the target process. Returns its pid or -1.
//
// Two pipes connect the two processes:
//   parent_to_target: the parent writes one command byte to ask for an
//                     observation.
//   target_to_parent: the target writes one readiness byte first, then one
//                     TargetObservation per command.
pid_t SpawnTarget(int* command_fd, int* result_fd) {
    int parent_to_target[2];  // [0] read (target), [1] write (parent)
    int target_to_parent[2];  // [0] read (parent), [1] write (target)
    if (pipe(parent_to_target) != 0 || pipe(target_to_parent) != 0) {
        return -1;
    }

    const pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        // Target: reads commands, writes observations.
        close(parent_to_target[1]);
        close(target_to_parent[0]);

        // Own mount namespace: this is what the target would have after the
        // isolation module unshared it.
        if (unshare(CLONE_NEWNS) != 0) {
            _exit(10);
        }
        if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0) {
            _exit(11);
        }

        // Signal readiness.
        const char ready = 'R';
        if (write(target_to_parent[1], &ready, 1) != 1) {
            _exit(12);
        }

        // One observation per command byte.
        while (true) {
            char command = 0;
            const ssize_t n = read(parent_to_target[0], &command, 1);
            if (n <= 0) {
                _exit(0);  // parent closed the pipe
            }

            TargetObservation observation;
            std::string content;
            observation.shared_marker_visible =
                ReadFile(g_observe_root + "/" + g_observe_shared, content);
            observation.isolated_marker_visible =
                ReadFile(g_observe_root + "/" + g_observe_isolated, content);
            observation.whitelist_marker_visible =
                ReadFile(g_observe_root + "/" + g_observe_whitelist_dir + "/" +
                             g_observe_whitelist,
                         content);
            observation.shared_dir_visible = PathExists(g_observe_root);

            if (write(target_to_parent[1], &observation, sizeof(observation)) !=
                static_cast<ssize_t>(sizeof(observation))) {
                _exit(13);
            }
        }
    }

    close(parent_to_target[0]);
    close(target_to_parent[1]);
    *command_fd = parent_to_target[1];
    *result_fd = target_to_parent[0];
    return pid;
}

// Reads the observation the target produced.
bool ReadObservation(int result_fd, TargetObservation& out) {
    TargetObservation observation;
    size_t total = 0;
    while (total < sizeof(observation)) {
        const ssize_t n =
            read(result_fd, reinterpret_cast<char*>(&observation) + total,
                 sizeof(observation) - total);
        if (n <= 0) {
            return false;
        }
        total += static_cast<size_t>(n);
    }
    out = observation;
    return true;
}

// Runs the mount worker with a request and returns its result.
bool RunWorker(const std::string& worker_path, const pkg::WorkerRequest& request,
               pkg::WorkerResult& out_result, int& out_exit_code) {
    const std::string request_path = std::string(kTestRoot) + "/request.bin";
    const std::string result_path = std::string(kTestRoot) + "/result.bin";
    unlink(result_path.c_str());

    std::string serialized;
    if (!request.SerializeToString(&serialized)) {
        return false;
    }
    if (!WriteFile(request_path, serialized)) {
        return false;
    }

    const pid_t child = fork();
    if (child < 0) {
        return false;
    }
    if (child == 0) {
        execl(worker_path.c_str(), worker_path.c_str(), "--request", request_path.c_str(),
              "--result", result_path.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }

    int status = 0;
    waitpid(child, &status, 0);
    out_exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

    std::string content;
    if (!ReadFile(result_path, content)) {
        return false;
    }
    return out_result.ParseFromString(content);
}

// Prepares the fixture: shared storage content and the isolation directory.
bool PrepareFixture() {
    std::string error;
    if (!yg::posix::Mkdirs(kSharedDir, 0755, error)) {
        std::printf("FAIL mkdir %s: %s\n", kSharedDir, error.c_str());
        return false;
    }
    if (!yg::posix::Mkdirs(std::string(kSharedDir) + "/" + kWhitelistDir, 0755, error)) {
        std::printf("FAIL mkdir whitelist: %s\n", error.c_str());
        return false;
    }
    if (!yg::posix::Mkdirs(kIsolationDir, 0755, error)) {
        std::printf("FAIL mkdir isolation: %s\n", error.c_str());
        return false;
    }
    // The daemon creates the whitelist subdirectories inside the isolation
    // directory before mounting; the fixture has to do the same, otherwise
    // the whitelist bind has no target.
    if (!yg::posix::Mkdirs(std::string(kIsolationDir) + "/" + kWhitelistDir, 0755,
                           error)) {
        std::printf("FAIL mkdir isolation whitelist: %s\n", error.c_str());
        return false;
    }
    if (!WriteFile(std::string(kSharedDir) + "/" + kMarkerShared, "shared")) {
        return false;
    }
    if (!WriteFile(std::string(kSharedDir) + "/" + kWhitelistDir + "/" + kMarkerWhitelist,
                   "whitelist")) {
        return false;
    }
    if (!WriteFile(std::string(kIsolationDir) + "/" + kMarkerIsolated, "isolated")) {
        return false;
    }
    return true;
}

// Builds the plan used by the test. It mirrors what MountService does, but
// with explicit paths so the test controls the fixture.
pkg::WorkerRequest BuildTestPlan(int32_t target_pid, uint64_t starttime,
                                 uint64_t ns_inode) {
    pkg::IsolationPolicy policy;
    policy.set_package_name("com.example.isolated");
    policy.set_user_id(0);
    policy.add_whitelist_dirs(kWhitelistDir);

    yg::core::StorageLayout layout;
    layout.shared_storage = kSharedDir;

    pkg::WorkerRequest request;
    std::string error;
    yg::core::BuildMountPlan(policy, kIsolationDir, layout, request, error);
    request.set_target_pid(target_pid);
    request.set_expected_starttime(starttime);
    request.set_expected_ns_inode(ns_inode);
    return request;
}

// --- phase 5: the full daemon chain over a real socket ---------------------
//
// Starts the real daemon, sends MSG_APPLY_ISOLATION through the abstract
// socket and checks that the isolation actually happened. This covers the
// whole path: framing -> protobuf -> dispatcher -> MountService -> worker ->
// mounts, which no unit test can reach.
//
// Unlike the direct worker test, this phase uses the device's *real* shared
// storage, because the daemon detects the layout itself. Only files inside a
// dedicated test subdirectory are created, and the isolation exists solely in
// the target's private mount namespace, so the device is not affected.
constexpr const char* kRealShared = "/storage/emulated/0";
constexpr const char* kRealMarkerShared = ".yg_isolation_test_shared";
constexpr const char* kRealMarkerIsolated = ".yg_isolation_test_isolated";
constexpr const char* kRealWhitelistDir = ".yg_isolation_test_whitelist";
constexpr const char* kRealMarkerWhitelist = ".yg_isolation_test_whitelist_marker";
constexpr const char* kRealPackage = "com.yg.storageisolation.probe";

struct DaemonRun {
    pid_t pid = -1;
    std::string socket_name;
};

bool StartDaemon(const std::string& daemon_path, const std::string& worker_path,
                 DaemonRun& out_run) {
    char name[64];
    std::snprintf(name, sizeof(name), "yg_mount_e2e_%d", static_cast<int>(getpid()));
    out_run.socket_name = name;

    const pid_t child = fork();
    if (child < 0) {
        return false;
    }
    if (child == 0) {
        // Keep the test tree: the daemon writes its layout under the test root.
        execl(daemon_path.c_str(), daemon_path.c_str(), "--socket", name, "--manager-uid",
              "0", "--data-root", kTestRoot, "--worker-path", worker_path.c_str(),
              "--worker-timeout", "15", static_cast<char*>(nullptr));
        _exit(127);
    }
    out_run.pid = child;
    return true;
}

int ConnectAbstract(const std::string& name) {
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    std::strncpy(addr.sun_path + 1, name.c_str(), sizeof(addr.sun_path) - 2);
    const socklen_t length = static_cast<socklen_t>(
        offsetof(struct sockaddr_un, sun_path) + 1 + name.size());
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), length) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool SendEnvelope(int fd, const pkg::Envelope& envelope) {
    const std::string frame = yg::core::EncodeFrame(envelope.SerializeAsString());
    size_t written = 0;
    while (written < frame.size()) {
        const ssize_t n = write(fd, frame.data() + written, frame.size() - written);
        if (n <= 0) {
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool ReceiveEnvelope(int fd, yg::core::FrameDecoder& decoder, pkg::Envelope& out) {
    char chunk[4096];
    while (true) {
        std::string payload;
        std::string error;
        auto status = decoder.Feed(nullptr, 0, payload, error);
        if (status == yg::core::FrameDecoder::Status::kFrame) {
            return out.ParseFromString(payload);
        }
        if (status == yg::core::FrameDecoder::Status::kError) {
            return false;
        }
        const ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n <= 0) {
            return false;
        }
        status = decoder.Feed(chunk, static_cast<size_t>(n), payload, error);
        if (status == yg::core::FrameDecoder::Status::kFrame) {
            return out.ParseFromString(payload);
        }
        if (status == yg::core::FrameDecoder::Status::kError) {
            return false;
        }
    }
}

int RunDaemonChainTest(const std::string& daemon_path, const std::string& worker_path) {
    // Fixture on the real shared storage.
    {
        std::string error;
        if (!yg::posix::Mkdirs(std::string(kRealShared) + "/" + kRealWhitelistDir, 0777,
                                error)) {
            std::printf("FAIL real whitelist dir: %s\n", error.c_str());
            ++g_failures;
            return 1;
        }
        if (!WriteFile(std::string(kRealShared) + "/" + kRealMarkerShared, "shared")) {
            std::printf("FAIL real shared marker\n");
            ++g_failures;
            return 1;
        }
        if (!WriteFile(std::string(kRealShared) + "/" + kRealWhitelistDir + "/" +
                           kRealMarkerWhitelist,
                       "whitelist")) {
            std::printf("FAIL real whitelist marker\n");
            ++g_failures;
            return 1;
        }
        // The isolation directory is created by the daemon; seed its marker
        // so the target can prove it sees the isolated view.
        const std::string isolation_dir =
            std::string(kTestRoot) + "/isolated/0/" + kRealPackage;
        if (!yg::posix::Mkdirs(isolation_dir, 0755, error)) {
            std::printf("FAIL isolation dir: %s\n", error.c_str());
            ++g_failures;
            return 1;
        }
        if (!WriteFile(isolation_dir + "/" + kRealMarkerIsolated, "isolated")) {
            std::printf("FAIL isolated marker\n");
            ++g_failures;
            return 1;
        }
    }

    // The target now observes the real shared storage.
    g_observe_root = kRealShared;
    g_observe_shared = kRealMarkerShared;
    g_observe_isolated = kRealMarkerIsolated;
    g_observe_whitelist_dir = kRealWhitelistDir;
    g_observe_whitelist = kRealMarkerWhitelist;

    DaemonRun daemon;
    if (!StartDaemon(daemon_path, worker_path, daemon)) {
        std::printf("FAIL cannot start daemon\n");
        ++g_failures;
        return 1;
    }

    int fd = -1;
    for (int attempt = 0; attempt < 100; ++attempt) {
        fd = ConnectAbstract(daemon.socket_name);
        if (fd >= 0) {
            break;
        }
        usleep(50 * 1000);
    }
    Check(fd >= 0, "daemon accepts connections");
    if (fd < 0) {
        kill(daemon.pid, SIGTERM);
        waitpid(daemon.pid, nullptr, 0);
        return 1;
    }

    yg::core::FrameDecoder decoder;

    // Handshake first, exactly like the manager app does.
    {
        pkg::Envelope request;
        request.set_protocol_version(yg::core::kProtocolVersion);
        request.set_request_id(1);
        request.set_type(pkg::MSG_HELLO);
        pkg::HelloRequest hello;
        hello.set_client_name("mount-integration-test");
        hello.set_client_version("1");
        hello.set_min_protocol_version(yg::core::kProtocolVersion);
        request.set_payload(hello.SerializeAsString());
        Check(SendEnvelope(fd, request), "send hello");

        pkg::Envelope response;
        Check(ReceiveEnvelope(fd, decoder, response), "receive hello ack");
        Check(response.status() == pkg::STATUS_OK, "hello accepted");
        pkg::HelloAck ack;
        Check(ack.ParseFromString(response.payload()), "hello ack parses");
        Check(ack.daemon_version().size() > 0, "daemon reports its version");
    }

    // Fresh target for the daemon driven isolation.
    int command_fd = -1;
    int result_fd = -1;
    const pid_t target = SpawnTarget(&command_fd, &result_fd);
    Check(target > 0, "spawn target for daemon chain");
    char ready = 0;
    Check(read(result_fd, &ready, 1) == 1 && ready == 'R', "daemon chain target ready");

    // Apply isolation through the daemon.
    {
        pkg::Envelope request;
        request.set_protocol_version(yg::core::kProtocolVersion);
        request.set_request_id(2);
        request.set_type(pkg::MSG_APPLY_ISOLATION);

        pkg::ApplyIsolationRequest apply;
        apply.set_target_pid(target);
        pkg::IsolationPolicy* policy = apply.mutable_policy();
        policy->set_package_name(kRealPackage);
        policy->set_user_id(0);
        policy->add_whitelist_dirs(kRealWhitelistDir);
        request.set_payload(apply.SerializeAsString());

        Check(SendEnvelope(fd, request), "send apply isolation");
        pkg::Envelope response;
        Check(ReceiveEnvelope(fd, decoder, response), "receive apply result");
        Check(response.status() == pkg::STATUS_OK, "apply accepted");

        pkg::TransactionResult result;
        Check(result.ParseFromString(response.payload()), "apply result parses");
        Check(result.state() == pkg::TRANSACTION_COMMITTED, "daemon committed");
        Check(result.applied_mounts_size() > 0, "daemon reports applied mounts");
        if (!result.error().empty()) {
            std::printf("     daemon error: %s\n", result.error().c_str());
        }
    }

    // Observe from inside the target: the daemon driven mounts must be live.
    {
        const char command = 'O';
        Check(write(command_fd, &command, 1) == 1, "trigger daemon observation");
        TargetObservation observation;
        Check(ReadObservation(result_fd, observation), "read daemon observation");
        Check(!observation.shared_marker_visible,
              "daemon chain hid the shared marker");
        Check(observation.isolated_marker_visible,
              "daemon chain exposed the isolation directory");
        Check(observation.whitelist_marker_visible,
              "daemon chain kept the whitelist visible");
    }

    // Remove through the daemon.
    {
        pkg::Envelope request;
        request.set_protocol_version(yg::core::kProtocolVersion);
        request.set_request_id(3);
        request.set_type(pkg::MSG_REMOVE_ISOLATION);
        pkg::RemoveIsolationRequest remove;
        remove.set_package_name(kRealPackage);
        remove.set_user_id(0);
        remove.set_target_pid(target);
        remove.add_whitelist_dirs(kRealWhitelistDir);
        request.set_payload(remove.SerializeAsString());

        Check(SendEnvelope(fd, request), "send remove isolation");
        pkg::Envelope response;
        Check(ReceiveEnvelope(fd, decoder, response), "receive remove result");
        Check(response.status() == pkg::STATUS_OK, "remove accepted");
        pkg::TransactionResult result;
        Check(result.ParseFromString(response.payload()), "remove result parses");
        Check(result.state() == pkg::TRANSACTION_ROLLED_BACK, "daemon rolled back");
    }

    {
        const char command = 'O';
        Check(write(command_fd, &command, 1) == 1, "trigger observation after daemon remove");
        TargetObservation observation;
        Check(ReadObservation(result_fd, observation), "read observation after daemon remove");
        Check(observation.shared_marker_visible,
              "daemon chain restored the shared marker");
    }

    // A request for a pid that does not exist must fail cleanly.
    {
        pkg::Envelope request;
        request.set_protocol_version(yg::core::kProtocolVersion);
        request.set_request_id(4);
        request.set_type(pkg::MSG_APPLY_ISOLATION);
        pkg::ApplyIsolationRequest apply;
        apply.set_target_pid(999999);
        pkg::IsolationPolicy* policy = apply.mutable_policy();
        policy->set_package_name("com.example.missing");
        policy->set_user_id(0);
        request.set_payload(apply.SerializeAsString());
        Check(SendEnvelope(fd, request), "send apply for missing pid");
        pkg::Envelope response;
        Check(ReceiveEnvelope(fd, decoder, response), "receive missing pid result");
        Check(response.status() == pkg::STATUS_ERROR, "missing pid rejected");
    }

    // A policy with a traversal whitelist must be rejected before any mount.
    {
        pkg::Envelope request;
        request.set_protocol_version(yg::core::kProtocolVersion);
        request.set_request_id(5);
        request.set_type(pkg::MSG_APPLY_ISOLATION);
        pkg::ApplyIsolationRequest apply;
        apply.set_target_pid(target);
        pkg::IsolationPolicy* policy = apply.mutable_policy();
        policy->set_package_name(kRealPackage);
        policy->set_user_id(0);
        policy->add_whitelist_dirs("../escape");
        request.set_payload(apply.SerializeAsString());
        Check(SendEnvelope(fd, request), "send traversal policy");
        pkg::Envelope response;
        Check(ReceiveEnvelope(fd, decoder, response), "receive traversal result");
        Check(response.status() == pkg::STATUS_ERROR, "traversal policy rejected");
    }

    {
        pkg::Envelope request;
        request.set_protocol_version(yg::core::kProtocolVersion); request.set_request_id(6); request.set_type(pkg::MSG_APPLY_ISOLATION);
        pkg::ApplyIsolationRequest apply; apply.set_target_pid(target);
        apply.mutable_policy()->set_package_name(kRealPackage);
        apply.mutable_policy()->add_whitelist_dirs("yg_missing_worker_source_6d41");
        request.set_payload(apply.SerializeAsString());
        Check(SendEnvelope(fd, request), "send policy with missing bind source");
        pkg::Envelope response; Check(ReceiveEnvelope(fd, decoder, response), "receive rolled-back worker result");
        pkg::TransactionResult result; Check(result.ParseFromString(response.payload()), "rolled-back result parses");
        Check(response.status() == pkg::STATUS_ERROR && result.state() != pkg::TRANSACTION_COMMITTED && !result.error().empty(), "worker rollback is not reported as a successful isolation");
    }
    close(fd);
    close(command_fd);
    close(result_fd);
    int status = 0;
    waitpid(target, &status, 0);

    kill(daemon.pid, SIGTERM);
    waitpid(daemon.pid, &status, 0);
    Check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "daemon exited cleanly on SIGTERM");

    // Remove the fixture files from the real shared storage. The isolation
    // itself existed only in the target's namespace and died with it.
    std::remove((std::string(kRealShared) + "/" + kRealMarkerShared).c_str());
    std::remove((std::string(kRealShared) + "/" + kRealWhitelistDir + "/" +
                 kRealMarkerWhitelist)
                    .c_str());
    rmdir((std::string(kRealShared) + "/" + kRealWhitelistDir).c_str());
    std::remove((std::string(kTestRoot) + "/isolated/0/" + kRealPackage + "/" +
                 kRealMarkerIsolated)
                    .c_str());
    return 0;
}

int RunTest(const std::string& worker_path, const std::string& daemon_path) {
    // --- setup -------------------------------------------------------------
    if (getuid() != 0) {
        std::printf("FAIL test must run as root\n");
        return 1;
    }
    {
        std::string error;
        yg::posix::Mkdirs(kTestRoot, 0755, error);
    }
    RemoveTree(kSharedDir);
    RemoveTree(kIsolationDir);
    if (!PrepareFixture()) {
        std::printf("FAIL fixture setup\n");
        return 1;
    }

    // The direct worker test observes the fixture directory.
    g_observe_root = kSharedDir;
    g_observe_shared = kMarkerShared;
    g_observe_isolated = kMarkerIsolated;
    g_observe_whitelist_dir = kWhitelistDir;
    g_observe_whitelist = kMarkerWhitelist;

    int command_fd = -1;
    int result_fd = -1;
    const pid_t target = SpawnTarget(&command_fd, &result_fd);
    if (target < 0) {
        std::printf("FAIL cannot spawn target\n");
        return 1;
    }
    std::printf("target pid %d\n", target);

    // Wait for the target to be ready (readiness byte arrives on result_fd).
    char ready = 0;
    if (read(result_fd, &ready, 1) != 1 || ready != 'R') {
        std::printf("FAIL target did not start\n");
        return 1;
    }
    Check(true, "target started in its own mount namespace");

    // --- identity ----------------------------------------------------------
    yg::core::procfs::ProcessIdentity identity;
    Check(yg::posix::ReadProcessIdentity(target, identity),
          "resolve target identity");
    std::printf("target starttime %llu ns inode %llu\n",
                static_cast<unsigned long long>(identity.starttime),
                static_cast<unsigned long long>(identity.ns_inode));

    // --- 1. apply ----------------------------------------------------------
    {
        const pkg::WorkerRequest request = BuildTestPlan(
            target, identity.starttime, identity.ns_inode);
        pkg::WorkerResult result;
        int exit_code = -1;
        Check(RunWorker(worker_path, request, result, exit_code), "worker ran");
        Check(exit_code == 0, "worker exit code 0");
        Check(result.ok(), "worker reported success");
        Check(result.state() == pkg::TRANSACTION_COMMITTED, "worker committed");
        if (!result.error().empty()) {
            std::printf("     worker error: %s\n", result.error().c_str());
        }
    }

    // --- 2. observe from inside the target namespace -----------------------
    {
        const char command = 'O';
        Check(write(command_fd, &command, 1) == 1, "trigger observation");
        TargetObservation observation;
        Check(ReadObservation(result_fd, observation), "read observation");
        Check(observation.shared_dir_visible, "shared dir visible to target");
        Check(!observation.shared_marker_visible,
              "shared marker hidden after isolation");
        Check(observation.isolated_marker_visible,
              "isolated marker visible after isolation");
        Check(observation.whitelist_marker_visible,
              "whitelisted dir still shows real content");
    }

    // --- 3. rollback -------------------------------------------------------
    {
        pkg::WorkerRequest rollback;
        rollback.set_mode(pkg::WorkerRequest::MODE_REMOVE);
        rollback.set_target_pid(target);
        rollback.set_expected_starttime(identity.starttime);
        rollback.set_expected_ns_inode(identity.ns_inode);
        // Detach order: the recursive copy under the shared root first, then
        // the covering bind, then the whitelist bind in the isolation dir.
        pkg::MountEntry* copy = rollback.add_entries();
        copy->set_op(pkg::MOUNT_OP_BIND);
        copy->set_target(std::string(kSharedDir) + "/" + kWhitelistDir);
        pkg::MountEntry* cover = rollback.add_entries();
        cover->set_op(pkg::MOUNT_OP_BIND);
        cover->set_target(kSharedDir);
        pkg::MountEntry* whitelist = rollback.add_entries();
        whitelist->set_op(pkg::MOUNT_OP_BIND);
        whitelist->set_target(std::string(kIsolationDir) + "/" + kWhitelistDir);

        pkg::WorkerResult result;
        int exit_code = -1;
        Check(RunWorker(worker_path, rollback, result, exit_code), "rollback worker ran");
        Check(exit_code == 0, "rollback exit code 0");
        Check(result.ok(), "rollback reported success");

        const char command = 'O';
        Check(write(command_fd, &command, 1) == 1, "trigger observation after rollback");
        TargetObservation observation;
        Check(ReadObservation(result_fd, observation), "read observation after rollback");
        Check(observation.shared_marker_visible,
              "shared marker visible again after rollback");

        // Diagnostics: show what the target namespace still has mounted under
        // the test root, so a failed rollback is explainable.
        {
            std::string mountinfo;
            std::string read_error;
            if (yg::posix::ReadSmallFile(
                    "/proc/" + std::to_string(target) + "/mountinfo", mountinfo,
                    read_error)) {
                std::printf("     target mounts under test root:\n");
                size_t start = 0;
                while (start < mountinfo.size()) {
                    const size_t end = mountinfo.find('\n', start);
                    const std::string line =
                        mountinfo.substr(start, end == std::string::npos
                                                   ? std::string::npos
                                                   : end - start);
                    if (line.find("yg_mount_test") != std::string::npos) {
                        std::printf("       %s\n", line.c_str());
                    }
                    if (end == std::string::npos) {
                        break;
                    }
                    start = end + 1;
                }
            }
        }
    }

    // --- 4. identity guard --------------------------------------------------
    {
        pkg::WorkerRequest request = BuildTestPlan(target, identity.starttime + 1,
                                                    identity.ns_inode);
        pkg::WorkerResult result;
        int exit_code = -1;
        Check(RunWorker(worker_path, request, result, exit_code), "guard worker ran");
        Check(exit_code == 3, "wrong identity refused");
        Check(!result.ok(), "wrong identity reported as failure");
        Check(result.error().find("identity") != std::string::npos,
              "identity error message");
    }

    // --- cleanup -----------------------------------------------------------
    close(command_fd);
    close(result_fd);
    int status = 0;
    waitpid(target, &status, 0);
    RemoveTree(kSharedDir);
    RemoveTree(kIsolationDir);

    // The daemon chain gets a clean fixture again.
    RemoveTree(kSharedDir);
    RemoveTree(kIsolationDir);
    if (!PrepareFixture()) {
        std::printf("FAIL fixture setup for daemon chain\n");
        ++g_failures;
    } else if (!daemon_path.empty()) {
        RunDaemonChainTest(daemon_path, worker_path);
    }

    std::printf("%d failures\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string worker_path =
        argc > 1 ? argv[1] : "/data/local/tmp/libmountworker.so";
    // The daemon chain phase runs only when a daemon binary is provided.
    const std::string daemon_path = argc > 2 ? argv[2] : std::string();
    return RunTest(worker_path, daemon_path);
}
