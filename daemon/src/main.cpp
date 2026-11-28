// SPDX-License-Identifier: Apache-2.0
//
// Entry point of the Storage Isolation root daemon.
//
// The daemon runs as root, serves the manager app over an abstract unix
// socket and answers requests through the core dispatcher. Mount work runs
// in the separate mount worker process; the daemon only orchestrates.
#include <errno.h>
#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <getopt.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/wait.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/protocol.h"
#include "posix/mount_service.h"
#include "posix/export_engine.h"
#include "posix/monitor_service.h"
#include "posix/manager_service.h"
#include "posix/server.h"
#include "posix/settings_store.h"
#include "posix/policy_store.h"
#include "posix/mount_ops.h"
#include "core/mount_planner.h"
#include "core/procfs.h"
#include "core/rule_reload.h"

namespace {

namespace pkg = yg::storage_isolation::v1;

constexpr const char* kDaemonVersion = "0.8.5";
constexpr const char* kModuleRoot = "/data/adb/modules/yg_storage_isolation";

yg::posix::Server* g_server = nullptr;
std::unique_ptr<yg::posix::MountService> g_mount_service;

void OnSignal(int /*signal*/) {
    if (g_server != nullptr) {
        g_server->Stop();
    }
}

void DaemonLog(const char* fmt, ...) {
    time_t now = time(nullptr);
    struct tm local_tm{};
    char ts[32] = "0000-00-00 00:00:00";
    if (localtime_r(&now, &local_tm) != nullptr) {
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &local_tm);
    }
    std::fprintf(stderr, "[%s] ", ts);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stderr, fmt, args);
    va_end(args);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

int64_t NowWallMs() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

bool ModuleProvidesEarlyIsolation() {
    const std::string root(kModuleRoot);
    struct stat st{};
    return stat((root + "/module.prop").c_str(), &st) == 0 &&
           access((root + "/disable").c_str(), F_OK) != 0 &&
           access((root + "/remove").c_str(), F_OK) != 0;
}

bool BootStorageReady(int user_id) {
#ifdef __ANDROID__
    char value[PROP_VALUE_MAX]{};
    __system_property_get("sys.boot_completed", value);
    if (strcmp(value, "1") != 0) return false;
    __system_property_get("ro.crypto.type", value);
    if (strcmp(value, "file") == 0) {
        const auto ce = "sys.user." + std::to_string(user_id) + ".ce_available";
        if (__system_property_get(ce.c_str(), value) <= 0) return false;
        return strcmp(value, "true") == 0 || strcmp(value, "1") == 0;
    }
#else
    (void)user_id;
#endif
    return true;
}

void ForceStopPackage(int user_id, const std::string& package_name) {
    const pid_t child = fork();
    if (child == 0) {
        const std::string user = std::to_string(user_id);
        execl("/system/bin/am", "am", "force-stop", "--user", user.c_str(),
              package_name.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    if (child > 0) {
        int status = 0;
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    }
}

void PrintUsage(const char* argv0) {
    std::fprintf(stderr,
                 "usage: %s [options]\n"
                 "  --socket NAME        abstract socket name (default: %s)\n"
                 "  --manager-uid UID    uid allowed to connect (default: 0)\n"
                 "  --idle-timeout SEC   idle connection timeout (default: 300)\n"
                 "  --data-root PATH     isolation data root (default: %s)\n"
                 "  --worker-path PATH   mount worker executable (default: %s)\n"
                 "  --worker-timeout SEC mount worker timeout (default: 10)\n"
                 "  --version            print version and exit\n"
                 "  --help               print this help and exit\n",
                 argv0, yg::core::kSocketName, yg::posix::kDefaultDataRoot,
                 yg::posix::kDefaultWorkerPath);
}

// Registers the built-in control channel handlers (step 1 protocol).
void RegisterControlHandlers(yg::posix::Server& server, yg::posix::ExportEngine& export_engine) {
    // MSG_HELLO: handshake. The client announces itself; the daemon replies
    // with the negotiated protocol version and its own version string.
    server.dispatcher().Register(
        pkg::MSG_HELLO,
        [](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            pkg::HelloRequest hello;
            if (!request.payload().empty() &&
                !hello.ParseFromString(request.payload())) {
                out = yg::core::MakeResponse(request, pkg::MSG_HELLO_ACK,
                                              pkg::STATUS_BAD_REQUEST,
                                              "malformed HelloRequest");
                return true;
            }

            pkg::HelloAck ack;
            ack.set_protocol_version(yg::core::kProtocolVersion);
            ack.set_daemon_version(kDaemonVersion);
            ack.set_authorized(true);
            out = yg::core::MakeResponse(request, pkg::MSG_HELLO_ACK, pkg::STATUS_OK,
                                          ack);
            return true;
        });

    // MSG_PING: liveness probe with a round trip timestamp.
    server.dispatcher().Register(
        pkg::MSG_PING,
        [](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            pkg::Ping ping;
            if (!request.payload().empty() && !ping.ParseFromString(request.payload())) {
                out = yg::core::MakeResponse(request, pkg::MSG_PONG,
                                              pkg::STATUS_BAD_REQUEST, "malformed Ping");
                return true;
            }

            pkg::Pong pong;
            pong.set_client_time_ms(ping.client_time_ms());
            pong.set_daemon_time_ms(NowWallMs());
            out = yg::core::MakeResponse(request, pkg::MSG_PONG, pkg::STATUS_OK, pong);
            return true;
        });

    // MSG_GET_STATUS: daemon state for the diagnostics screen.
    server.dispatcher().Register(
        pkg::MSG_GET_STATUS,
        [&server, &export_engine](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            pkg::ServiceStatus status;
            status.set_daemon_version(kDaemonVersion);
            status.set_uptime_ms(0);
            status.set_active_connections(static_cast<uint32_t>(server.connection_count()));
            status.set_events_pending(export_engine.pending_events());
            out = yg::core::MakeResponse(request, pkg::MSG_STATUS, pkg::STATUS_OK, status);
            return true;
        });
}

// Registers the isolation handlers (step 2 protocol).
void RegisterMountHandlers(yg::posix::Server& server) {
    // MSG_APPLY_ISOLATION: run one isolation transaction through the mount
    // worker. The payload carries ApplyIsolationRequest; the reply carries
    // TransactionResult. STATUS_OK means COMMITTED; anything else carries
    // the failure in status, error_message and the payload's state field.
    server.dispatcher().Register(
        pkg::MSG_APPLY_ISOLATION,
        [](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            if (g_mount_service == nullptr) {
                out = yg::core::MakeResponse(request, request.type(), pkg::STATUS_ERROR,
                                              "mount service not initialized");
                return true;
            }
            pkg::ApplyIsolationRequest apply;
            if (!apply.ParseFromString(request.payload())) {
                out = yg::core::MakeResponse(request, request.type(),
                                              pkg::STATUS_BAD_REQUEST,
                                              "malformed ApplyIsolationRequest");
                return true;
            }
            const pkg::TransactionResult result = g_mount_service->Apply(apply);
            const pkg::Status status = result.state() == pkg::TRANSACTION_COMMITTED
                                           ? pkg::STATUS_OK
                                           : pkg::STATUS_ERROR;
            pkg::Envelope response =
                yg::core::MakeResponse(request, request.type(), status, result);
            if (!result.error().empty()) {
                response.set_error_message(result.error());
            }
            out = response;
            return true;
        });

    // MSG_REMOVE_ISOLATION: roll back the isolation of one process.
    server.dispatcher().Register(
        pkg::MSG_REMOVE_ISOLATION,
        [](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            if (g_mount_service == nullptr) {
                out = yg::core::MakeResponse(request, request.type(), pkg::STATUS_ERROR,
                                              "mount service not initialized");
                return true;
            }
            pkg::RemoveIsolationRequest remove;
            if (!remove.ParseFromString(request.payload())) {
                out = yg::core::MakeResponse(request, request.type(),
                                              pkg::STATUS_BAD_REQUEST,
                                              "malformed RemoveIsolationRequest");
                return true;
            }
            const pkg::TransactionResult result = g_mount_service->Remove(remove);
            const pkg::Status status = result.state() == pkg::TRANSACTION_ROLLED_BACK
                                           ? pkg::STATUS_OK
                                           : pkg::STATUS_ERROR;
            pkg::Envelope response =
                yg::core::MakeResponse(request, request.type(), status, result);
            if (!result.error().empty()) {
                response.set_error_message(result.error());
            }
            out = response;
            return true;
        });
}

}  // namespace

int main(int argc, char** argv) {
    yg::posix::ServerConfig server_config;
    yg::posix::MountServiceConfig mount_config;
    bool restore = false, early = false;
    pkg::ManagerSettings saved_settings;

    static const option kLongOptions[] = {
        {"socket", required_argument, nullptr, 's'},
        {"manager-uid", required_argument, nullptr, 'u'},
        {"idle-timeout", required_argument, nullptr, 't'},
        {"data-root", required_argument, nullptr, 'd'},
        {"worker-path", required_argument, nullptr, 'w'},
        {"worker-timeout", required_argument, nullptr, 'W'},
        {"version", no_argument, nullptr, 'v'},
        {"help", no_argument, nullptr, 'h'},
        {"restore", no_argument, nullptr, 'r'},
        {"early", no_argument, nullptr, 'e'},
        {nullptr, 0, nullptr, 0},
    };

    while (true) {
        int option_index = 0;
        const int c = getopt_long(argc, argv, "s:u:t:d:w:W:vhre", kLongOptions,
                                   &option_index);
        if (c == -1) {
            break;
        }
        switch (c) {
            case 'r': restore = true; break;
            case 'e': early = true; break;
            case 's':
                server_config.socket_name = optarg;
                break;
            case 'u':
                server_config.manager_uid = static_cast<uid_t>(strtoul(optarg, nullptr, 10));
                break;
            case 't':
                server_config.idle_timeout_seconds = atoi(optarg);
                break;
            case 'd':
                mount_config.data_root = optarg;
                break;
            case 'w':
                mount_config.worker_path = optarg;
                break;
            case 'W':
                mount_config.worker_timeout_seconds = atoi(optarg);
                break;
            case 'v':
                std::printf("%s\n", kDaemonVersion);
                return 0;
            case 'h':
                PrintUsage(argv[0]);
                return 0;
            default:
                PrintUsage(argv[0]);
                return 2;
        }
    }

    if (restore) {
        std::string error;
        if (!yg::posix::ReadSettings(mount_config.data_root, saved_settings, error)) { DaemonLog("restore refused: %s", error.c_str()); return 1; }
        if (!saved_settings.start_at_boot()) { DaemonLog("restore skipped: start_at_boot disabled"); return 0; }
        if (early && !saved_settings.early_start()) return 0;
        if (!yg::posix::SettingsManagerInstalled(saved_settings)) { DaemonLog("restore refused: manager installation changed"); return 1; }
        server_config.manager_uid = saved_settings.manager_uid();
    }

    // The mount service needs its directory layout before the first request.
    std::string layout_error;
    g_mount_service = std::make_unique<yg::posix::MountService>(mount_config);
    if (!g_mount_service->EnsureLayout(layout_error)) {
        DaemonLog("failed to prepare %s: %s",
                  mount_config.data_root.c_str(), layout_error.c_str());
        return 1;
    }
    const int root_fd = yg::posix::OpenDirectorySafely(mount_config.data_root);
    const int instance_lock = root_fd < 0 ? -1 : openat(root_fd, "manager-daemon.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (root_fd >= 0) close(root_fd);
    struct stat lock_stat{};
    if (instance_lock < 0 || fstat(instance_lock, &lock_stat) < 0 || !S_ISREG(lock_stat.st_mode) || lock_stat.st_uid != 0 || (lock_stat.st_mode & 0022)) { DaemonLog("unsafe daemon lock"); return 1; }
    if (flock(instance_lock, LOCK_EX | LOCK_NB) < 0) { close(instance_lock); return 0; }

    yg::posix::Server server(server_config);
    yg::posix::ExportEngine export_engine(mount_config.data_root);
    RegisterControlHandlers(server, export_engine);
    RegisterMountHandlers(server);
    yg::posix::RegisterManagerHandlers(server.dispatcher(), mount_config.data_root, server_config.manager_uid);
    yg::posix::MonitorService monitor(mount_config.data_root);
    int pending_monitor = restore && saved_settings.restore_monitor() ? 30 : 0;
    int pending_export = restore && saved_settings.restore_export() ? 30 : 0;
    for (const auto type : {pkg::MSG_MONITOR_START, pkg::MSG_MONITOR_STOP, pkg::MSG_MONITOR_STATUS, pkg::MSG_MONITOR_EVENTS, pkg::MSG_MONITOR_HISTORY, pkg::MSG_MONITOR_CLEAR}) {
        server.dispatcher().Register(type,
            [&monitor, &pending_monitor, type](const pkg::Envelope& request, pkg::Envelope& out) {
                if (type == pkg::MSG_MONITOR_EVENTS || type == pkg::MSG_MONITOR_HISTORY) {
                    pkg::MonitorReadRequest read;
                    if (!read.ParseFromString(request.payload())) {
                        out = yg::core::MakeResponse(request, type, pkg::STATUS_BAD_REQUEST, "malformed MonitorReadRequest");
                    } else if (read.package_mode() > 2 || read.result_filter() > 4 || read.packages_size() > 256 || read.path_keyword().size() > 4096) {
                        out = yg::core::MakeResponse(request, type, pkg::STATUS_BAD_REQUEST, "invalid monitor filter");
                    } else out = yg::core::MakeResponse(request, type, pkg::STATUS_OK,
                        type == pkg::MSG_MONITOR_HISTORY ? monitor.Query(read) : monitor.Read(read));
                    return true;
                }
                pkg::MonitorControlReply reply;
                pkg::MonitorConfig config;
                if (type == pkg::MSG_MONITOR_START) {
                    if (!config.ParseFromString(request.payload())) reply.set_error("malformed MonitorConfig");
                    else reply = monitor.Start(std::move(config));
                } else if (!request.payload().empty()) reply.set_error("monitor stop/status payload must be empty");
                else if (type == pkg::MSG_MONITOR_STOP) reply = monitor.Stop();
                else if (type == pkg::MSG_MONITOR_CLEAR) reply = monitor.Clear();
                else reply = monitor.Status();
                if (reply.ok() && (type == pkg::MSG_MONITOR_START || type == pkg::MSG_MONITOR_STOP)) pending_monitor = 0;
                out = yg::core::MakeResponse(request, type, reply.ok() ? pkg::STATUS_OK : pkg::STATUS_BAD_REQUEST, reply);
                if (!reply.ok()) out.set_error_message(reply.error());
                return true;
            });
    }
    for (const auto type : {pkg::MSG_EXPORT_START, pkg::MSG_EXPORT_STOP, pkg::MSG_EXPORT_STATUS}) {
        server.dispatcher().Register(type,
            [&export_engine, &pending_export, type](const pkg::Envelope& request, pkg::Envelope& out) {
                pkg::ExportControlReply reply;
                pkg::Status status = pkg::STATUS_OK;
                pkg::ExportEngineConfig config;
                if (type != pkg::MSG_EXPORT_STATUS && !config.ParseFromString(request.payload())) {
                    reply.set_error("malformed ExportEngineConfig");
                    status = pkg::STATUS_BAD_REQUEST;
                } else if (type == pkg::MSG_EXPORT_START) {
                    reply = export_engine.Start(std::move(config));
                    if (!reply.ok()) status = pkg::STATUS_BAD_REQUEST;
                } else if (type == pkg::MSG_EXPORT_STOP) {
                    reply = export_engine.StopRules(config);
                    if (!reply.ok()) status = pkg::STATUS_BAD_REQUEST;
                } else reply = export_engine.Status();
                if (reply.ok() && (type == pkg::MSG_EXPORT_START || type == pkg::MSG_EXPORT_STOP)) pending_export = 0;
                out = yg::core::MakeResponse(request, type, status, reply);
                if (!reply.ok()) out.set_error_message(reply.error());
                return true;
            });
    }
    auto push_exports = [&server, &export_engine]() {
        for (const auto& event : export_engine.TakeEvents()) {
            pkg::Envelope push;
            push.set_protocol_version(yg::core::kProtocolVersion);
            push.set_type(pkg::MSG_EVENT);
            push.set_payload(event.SerializeAsString());
            server.Broadcast(push);
        }
    };
    g_server = &server;

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = OnSignal;
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);

    // A broken client connection must not kill the daemon.
    signal(SIGPIPE, SIG_IGN);

    std::string error;
    if (!server.Start(error)) {
        DaemonLog("failed to start daemon: %s", error.c_str());
        return 1;
    }
    if (!server.SetEventSource(export_engine.event_fd(), push_exports, error)) {
        DaemonLog("%s", error.c_str());
        return 1;
    }
    server.SetEventAckHandler([&export_engine](uint64_t id) { export_engine.Acknowledge(id); });

    DaemonLog("yg-isolation daemon %s listening on @%s (worker %s)",
              kDaemonVersion, server_config.socket_name.c_str(),
              mount_config.worker_path.c_str());

    const auto pending_transactions = g_mount_service->pending_transaction_count();
    if (pending_transactions) DaemonLog("unresolved mount journals: %zu; retained for inspection, no stale-PID unmount", pending_transactions);
    auto next_restore = std::chrono::steady_clock::time_point::min();
    auto next_restore_mounts = std::chrono::steady_clock::time_point::min();
    auto next_rule_reload = std::chrono::steady_clock::time_point::min();
    std::vector<pkg::ManagerRule> restore_rules;
    std::map<std::pair<int32_t, uint64_t>, bool> isolated_processes;
    std::map<std::pair<int32_t, uint64_t>, std::string> last_isolation_error;
    std::string last_rule_file;
    yg::core::RuleSignatures last_rule_signature;
    bool have_last_fuse_setting = restore;
    bool last_fuse_setting = saved_settings.fuse_fixer_enabled();
    auto ReloadChangedRules = [&]() {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_rule_reload) return;
        next_rule_reload = now + std::chrono::seconds(1);
        std::string raw;
        std::string reload_error;
        bool restart_media_provider = false;
        pkg::ManagerSettings current_settings;
        const bool read_settings_ok =
            yg::posix::ReadSettings(mount_config.data_root, current_settings, reload_error);
        if (read_settings_ok) {
            if (!have_last_fuse_setting) {
                last_fuse_setting = current_settings.fuse_fixer_enabled();
                have_last_fuse_setting = true;
            } else if (current_settings.fuse_fixer_enabled() != last_fuse_setting) {
                last_fuse_setting = current_settings.fuse_fixer_enabled();
                restart_media_provider = true;
            }
        }
        if (!yg::posix::ReadSmallFile(mount_config.data_root + "/zygisk.rules", raw, reload_error)) return;
        if (raw == last_rule_file && !restart_media_provider) return;
        std::vector<pkg::ManagerRule> rules;
        if (!yg::core::ParseStoredRules(raw, rules, reload_error)) {
            DaemonLog("rule reload rejected: %s", reload_error.c_str());
            return;
        }
        yg::core::RuleSignatures next;
        for (const auto& rule : rules) {
            next[{rule.uid(), rule.policy().package_name()}] =
                {rule.disabled(), rule.policy().SerializeAsString()};
        }
        if (!last_rule_file.empty() && raw != last_rule_file) {
            for (const auto& item : yg::core::ChangedRulePackages(
                     last_rule_signature, next)) {
                ForceStopPackage(item.first / 100000, item.second);
                DaemonLog("rule reload stopped %s uid=%d",
                          item.second.c_str(), item.first);
                restart_media_provider = true;
            }
        }
        if (restart_media_provider && ModuleProvidesEarlyIsolation()) {
            const int manager_uid = (read_settings_ok && current_settings.manager_uid() > 0)
                ? current_settings.manager_uid()
                : (saved_settings.manager_uid() > 0
                    ? saved_settings.manager_uid()
                    : static_cast<int>(server_config.manager_uid));
            const int user_id = manager_uid >= 0 ? manager_uid / 100000 : 0;
            for (const char* package : {
                     "com.google.android.providers.media.module",
                     "com.android.providers.media.module"}) {
                ForceStopPackage(user_id, package);
            }
            DaemonLog("FuseFixer policy refresh stopped MediaProvider");
        }
        last_rule_file = std::move(raw);
        last_rule_signature = std::move(next);
    };
    auto RestoreMounts = [&]() {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_restore_mounts) return;
        const bool early_module = ModuleProvidesEarlyIsolation();
        next_restore_mounts = now + std::chrono::seconds(2);
        restore_rules.clear();
        if (!yg::posix::LoadStoredRules(mount_config.data_root, restore_rules, error) ||
            restore_rules.empty()) {
            return;
        }
        std::map<int32_t, std::vector<const pkg::ManagerRule*>> rules_by_uid;
        for (const pkg::ManagerRule& rule : restore_rules) {
            if (!rule.disabled()) rules_by_uid[rule.uid()].push_back(&rule);
        }
        if (rules_by_uid.empty()) return;
        std::set<std::pair<int32_t, uint64_t>> live_processes;
        DIR* proc = opendir("/proc");
        if (proc == nullptr) return;
        while (const dirent* entry = readdir(proc)) {
            char* end = nullptr;
            const long pid = strtol(entry->d_name, &end, 10);
            if (pid <= 0 || end == nullptr || *end != '\0') continue;
            struct stat proc_st{};
            if (fstatat(dirfd(proc), entry->d_name, &proc_st, 0) != 0 ||
                !rules_by_uid.count(static_cast<int32_t>(proc_st.st_uid))) {
                continue;
            }
            yg::core::procfs::ProcessIdentity identity;
            std::string ignored;
            if (!yg::posix::ReadProcessIdentity(static_cast<int32_t>(pid), identity)) continue;
            const auto uid_it = rules_by_uid.find(identity.uid);
            if (uid_it == rules_by_uid.end()) continue;
            for (const pkg::ManagerRule* rule_ptr : uid_it->second) {
                const pkg::ManagerRule& rule = *rule_ptr;
                if (!yg::core::procfs::ProcessNameMatchesPackage(
                        identity.command, rule.policy().package_name())) continue;
                std::string mountinfo;
                if (!yg::posix::ReadSmallFile("/proc/" + std::to_string(pid) + "/mountinfo", mountinfo, ignored)) continue;
                std::vector<yg::core::procfs::MountInfoEntry> mounts;
                if (!yg::core::procfs::ParseMountInfo(mountinfo, mounts)) continue;
                const std::string isolation_dir =
                    yg::core::IsolationDirFor(mount_config.data_root, rule.policy());
                const yg::core::PathExistsFn exists = [pid](const std::string& path) {
                    struct stat st{};
                    const std::string target_path = "/proc/" + std::to_string(pid) + "/root" + path;
                    return stat(target_path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
                };
                std::string shared;
                if (!yg::core::DetectSharedStorage(rule.policy().user_id(), mounts, exists,
                                                  shared, ignored)) continue;
                std::vector<std::string> storage_roots{shared};
                const auto aliases = yg::core::DetectSharedStorageAliases(
                    rule.policy().user_id(), mounts, exists);
                storage_roots.insert(storage_roots.end(), aliases.begin(), aliases.end());
                const auto missing = yg::core::MissingSharedStorageRoots(
                    mounts, storage_roots, isolation_dir);
                const auto process_key = std::make_pair(static_cast<int32_t>(pid), identity.starttime);
                live_processes.insert(process_key);
                if (missing.empty()) { isolated_processes[process_key] = true; continue; }
                if (isolated_processes.count(process_key) && !rule.policy().restore_mounts()) continue;
                const bool fully_unisolated = missing.size() == storage_roots.size();
                pkg::TransactionResult result;
                if (fully_unisolated) {
                    pkg::ApplyIsolationRequest request;
                    request.set_target_pid(static_cast<int32_t>(pid));
                    *request.mutable_policy() = rule.policy();
                    result = g_mount_service->Apply(request, &identity);
                } else {
                    result = g_mount_service->RestoreStorageCovers(
                        rule.policy(), static_cast<int32_t>(pid), missing, &identity);
                }
                if (result.state() == pkg::TRANSACTION_COMMITTED) {
                    isolated_processes[process_key] = true;
                    last_isolation_error.erase(process_key);
                    std::string missing_joined;
                    for (const std::string& path : missing) {
                        if (!missing_joined.empty()) missing_joined.push_back(' ');
                        missing_joined.append(path);
                    }
                    DaemonLog("%s isolation for %s pid=%ld tx=%s missing=[%s]",
                              fully_unisolated ? (early_module ? "applied" : "root-fallback isolated")
                                               : "restored",
                              rule.policy().package_name().c_str(), pid,
                              result.transaction_id().c_str(), missing_joined.c_str());
                } else {
                    const std::string err_key = std::to_string(static_cast<int>(result.state())) + ":" + result.error();
                    if (last_isolation_error[process_key] != err_key) {
                        last_isolation_error[process_key] = err_key;
                        DaemonLog("isolation failed for %s pid=%ld state=%d err=%s",
                                  rule.policy().package_name().c_str(), pid,
                                  static_cast<int>(result.state()),
                                  result.error().c_str());
                    }
                }
            }
        }
        closedir(proc);
        for (auto it = isolated_processes.begin(); it != isolated_processes.end();) {
            if (!live_processes.count(it->first)) it = isolated_processes.erase(it); else ++it;
        }
        for (auto it = last_isolation_error.begin(); it != last_isolation_error.end();) {
            if (!live_processes.count(it->first)) it = last_isolation_error.erase(it); else ++it;
        }
    };
    server.Run([&] {
        ReloadChangedRules();
        RestoreMounts();
        if (!pending_export && !pending_monitor) return;
        const auto now = std::chrono::steady_clock::now();
        if (now < next_restore) return;
        next_restore = now + std::chrono::seconds(5);
        if (!BootStorageReady(saved_settings.manager_uid() / 100000)) return;
        if (pending_export) {
            const auto reply = export_engine.Start(saved_settings.export_config());
            if (reply.ok()) { pending_export = 0; DaemonLog("boot export restored"); }
            else if (--pending_export == 0) DaemonLog("export restore failed: %s", reply.error().c_str());
        }
        if (pending_monitor) {
            const auto reply = monitor.Start(saved_settings.monitor_config());
            if (reply.ok()) { pending_monitor = 0; DaemonLog("boot monitor restored"); }
            else if (--pending_monitor == 0) DaemonLog("monitor restore failed: %s", reply.error().c_str());
        }
    });
    monitor.Stop();
    export_engine.Stop();
    server.Shutdown();
    g_server = nullptr;
    g_mount_service.reset();
    return 0;
}
