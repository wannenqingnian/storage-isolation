// SPDX-License-Identifier: Apache-2.0
#include <sys/types.h>
#include "zygisk.hpp"
#include "posix/mount_service.h"
#include "posix/mount_ops.h"
#include "posix/policy_store.h"
#include "core/policy.h"
#include "rules.h"
#include "monitor_hooks.h"
#include "provider_hooks.h"
#include "fuse_hooks.h"
#include "posix/settings_store.h"
#include <android/log.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/random.h>
#include <poll.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <sstream>
#include <chrono>
#include <cstdio>

namespace {
namespace pkg = yg::storage_isolation::v1;
constexpr const char* kTag = "YGZygisk";
constexpr uint32_t kHelloMagic = 0x59475a35;
constexpr uint32_t kFuseConfigMagic = 0x59474658;
using FusePolicySet = yg::FusePolicySet;
struct Hello {
    uint32_t magic = kHelloMagic;
    int32_t pid = 0;
    int32_t uid = 0;
    uint64_t starttime = 0;
    uint64_t token = 0;
    char package[256]{};
};
bool ReadJniString(JNIEnv* env, jstring value, std::string* output) {
    output->clear();
    if (env == nullptr || value == nullptr) return false;
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) return false;
    *output = chars;
    env->ReleaseStringUTFChars(value, chars);
    return true;
}
sockaddr_un Address(const Hello& hello) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    snprintf(address.sun_path + 1, sizeof(address.sun_path) - 1, "ygzyg_%d_%llx", hello.pid,
        static_cast<unsigned long long>(hello.token));
    return address;
}
socklen_t AddressSize(const sockaddr_un& address) {
    return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + strlen(address.sun_path + 1));
}
bool Transfer(int fd, void* data, size_t size, bool writing) {
    auto* bytes = static_cast<char*>(data);
    while (size) {
        const ssize_t count = writing ? send(fd, bytes, size, MSG_NOSIGNAL) : read(fd, bytes, size);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        bytes += count;
        size -= static_cast<size_t>(count);
    }
    return true;
}
void Timeout(int fd) {
    const timeval timeout{15, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}
bool Select(const Hello& hello, pkg::IsolationPolicy& policy) {
    const int fd = open("/data/adb/storage-isolation/zygisk.rules", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & 0022) || st.st_size > 65536) { close(fd); return false; }
    std::string contents;
    char buffer[4096];
    ssize_t n;
    while ((n = read(fd, buffer, sizeof(buffer))) > 0 && contents.size() <= 65536) contents.append(buffer, n);
    close(fd);
    if (contents.size() > 65536) return false;
    std::vector<pkg::ManagerRule> rules;
    std::string error;
    if (!yg::core::ParseStoredRules(contents, rules, error)) {
        __android_log_print(ANDROID_LOG_ERROR, kTag,
                            "cannot parse rules: %s", error.c_str());
        return false;
    }
    for (const auto& rule : rules) {
        if (!rule.disabled() && rule.uid() == hello.uid &&
            rule.policy().package_name() == hello.package) {
            policy = rule.policy();
            return true;
        }
    }
    return false;
}

bool ReadFuseFixerConfiguration(FusePolicySet* rules, bool* enabled) {
    if (rules == nullptr || enabled == nullptr) return false;
    pkg::ManagerSettings settings;
    std::string error;
    if (!yg::posix::ReadSettings("/data/adb/storage-isolation", settings, error)) {
        __android_log_print(ANDROID_LOG_WARN, kTag,
                            "FuseFixer settings unavailable: %s", error.c_str());
        return false;
    }
    if (!settings.fuse_fixer_enabled()) {
        __android_log_print(ANDROID_LOG_INFO, kTag, "FuseFixer disabled");
        return false;
    }
    const int fd = open("/data/adb/storage-isolation/zygisk.rules",
                        0 | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & 0022) || st.st_size > 65536) {
        close(fd);
        return false;
    }
    std::string contents;
    char buffer[4096];
    ssize_t count;
    while ((count = read(fd, buffer, sizeof(buffer))) > 0 &&
           contents.size() <= 65536) {
        contents.append(buffer, static_cast<size_t>(count));
    }
    close(fd);
    if (contents.size() > 65536) return false;
    std::vector<pkg::ManagerRule> stored;
    if (!yg::core::ParseStoredRules(contents, stored, error)) {
        __android_log_print(ANDROID_LOG_ERROR, kTag,
                            "cannot parse FuseFixer rules: %s", error.c_str());
        return false;
    }
    rules->clear();
    for (const auto& rule : stored) {
        if (!rule.disabled()) rules->push_back({rule.uid(), rule.policy()});
    }
    if (rules->empty()) return false;
    *enabled = true;
    return true;
}

bool SerializeFuseConfiguration(const FusePolicySet& rules, std::string* bytes) {
    if (bytes == nullptr || rules.size() > 256) return false;
    bytes->clear();
    uint32_t count = static_cast<uint32_t>(rules.size());
    bytes->append(reinterpret_cast<const char*>(&count), sizeof(count));
    for (const auto& rule : rules) {
        const std::string policy = rule.policy.SerializeAsString();
        if (policy.size() > 65536) return false;
        const uint32_t size = static_cast<uint32_t>(policy.size());
        bytes->append(reinterpret_cast<const char*>(&rule.uid), sizeof(rule.uid));
        bytes->append(reinterpret_cast<const char*>(&size), sizeof(size));
        bytes->append(policy);
        if (bytes->size() > 4 * 1024 * 1024) return false;
    }
    return true;
}

bool ParseFuseConfiguration(const std::string& bytes, FusePolicySet* rules) {
    if (rules == nullptr || bytes.size() < sizeof(uint32_t)) return false;
    rules->clear();
    size_t offset = 0;
    uint32_t count = 0;
    memcpy(&count, bytes.data(), sizeof(count));
    offset += sizeof(count);
    if (count > 256) return false;
    for (uint32_t index = 0; index < count; ++index) {
        int32_t uid = 0;
        uint32_t size = 0;
        if (bytes.size() - offset < sizeof(uid) + sizeof(size)) return false;
        memcpy(&uid, bytes.data() + offset, sizeof(uid));
        offset += sizeof(uid);
        memcpy(&size, bytes.data() + offset, sizeof(size));
        offset += sizeof(size);
        if (size > 65536 || bytes.size() - offset < size) return false;
        yg::FuseRule rule;
        if (!rule.policy.ParseFromArray(bytes.data() + offset, static_cast<int>(size))) return false;
        rule.uid = uid;
        rules->push_back(std::move(rule));
        offset += size;
    }
    return offset == bytes.size();
}

bool ReadFuseFixerFromCompanion(zygisk::Api* api, const Hello& hello,
                                FusePolicySet* rules, bool* enabled) {
    if (api == nullptr || rules == nullptr || enabled == nullptr) return false;
    *enabled = false;
    const int fd = api->connectCompanion();
    if (fd < 0) return false;
    Timeout(fd);
    Hello request = hello;
    request.magic = kFuseConfigMagic;
    uint8_t selected = 0;
    uint32_t size = 0;
    bool ok = Transfer(fd, &request, sizeof(request), true) &&
              Transfer(fd, &selected, 1, false);
    if (ok && selected) {
        ok = Transfer(fd, &size, sizeof(size), false) && size <= 262144;
        if (ok) {
            std::string bytes(size, '\0');
            ok = Transfer(fd, bytes.data(), size, false) &&
                 ParseFuseConfiguration(bytes, rules);
        }
    }
    close(fd);
    if (!ok) return false;
    *enabled = selected != 0;
    return true;
}

class Module : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api* api, JNIEnv* env) override {
        api_ = api;
        env_ = env;
        __android_log_print(ANDROID_LOG_DEBUG, kTag, "loaded pid=%d", getpid());
    }
    void preAppSpecialize(zygisk::AppSpecializeArgs* args) override {
        if (args->uid % 100000 < 10000 || args->uid % 100000 >= 20000) return;
        std::string nice_name;
        std::string app_data;
        ReadJniString(env_, args->nice_name, &nice_name);
        ReadJniString(env_, args->app_data_dir, &app_data);
        if (nice_name.find("providers.media") != std::string::npos ||
            (app_data.empty() && nice_name.empty())) {
            __android_log_print(ANDROID_LOG_INFO, kTag,
                                "specialize uid=%d nice=%s data=%d", args->uid,
                                nice_name.c_str(), app_data.empty() ? 0 : 1);
        }
        const char* package = strrchr(app_data.c_str(), '/');
        app_data_ = app_data;
        Hello hello;
        hello.pid = getpid();
        hello.uid = args->uid;
        if (yg::IsMediaProviderPackage(nice_name)) {
            snprintf(hello.package, sizeof(hello.package), "%s", nice_name.c_str());
        } else if (package && strlen(package + 1) < sizeof(hello.package)) {
            strcpy(hello.package, package + 1);
        }
        if (!hello.package[0]) return;
        if (yg::IsMediaProviderPackage(hello.package)) {
            hello_ = hello;
            bool fuse_enabled = false;
            fuse_requested_ = true;
            __android_log_print(ANDROID_LOG_INFO, kTag,
                                "MediaProvider specialized pid=%d package=%s data=%d",
                                getpid(), hello.package, app_data_.empty() ? 0 : 1);
            if (ReadFuseFixerFromCompanion(api_, hello, &fuse_rules_,
                                           &fuse_enabled)) {
                fuse_fixer_enabled_ = fuse_enabled;
                if (fuse_fixer_enabled_) {
                    __android_log_print(ANDROID_LOG_INFO, kTag,
                                        "FuseFixer requested pid=%d package=%s rules=%zu",
                                        getpid(), hello.package, fuse_rules_.size());
                } else {
                    __android_log_print(ANDROID_LOG_INFO, kTag,
                                        "FuseFixer disabled (FUSE monitor active) pid=%d package=%s",
                                        getpid(), hello.package);
                }
            } else {
                fuse_fixer_enabled_ = false;
                __android_log_print(ANDROID_LOG_WARN, kTag,
                                    "FuseFixer companion config unavailable (FUSE monitor active) pid=%d package=%s",
                                    getpid(), hello.package);
            }
            return;
        }
        __android_log_print(ANDROID_LOG_DEBUG, kTag, "candidate uid=%d package=%s",
                            hello.uid, hello.package);
        yg::core::procfs::ProcessIdentity before;
        if (!yg::posix::ReadProcessIdentity(getpid(), before)) return;
        hello.starttime = before.starttime;
        if (getrandom(&hello.token, sizeof(hello.token), GRND_NONBLOCK) != sizeof(hello.token)) return;
        const int fd = api_->connectCompanion();
        if (fd < 0) {
            __android_log_print(ANDROID_LOG_WARN, kTag,
                                "companion unavailable uid=%d package=%s",
                                hello.uid, hello.package);
            return;
        }
        Timeout(fd);
        uint8_t selected = 0;
        if (Transfer(fd, &hello, sizeof(hello), true) && Transfer(fd, &selected, 1, false)) {
            selected_ = selected & 1;
            monitor_ = selected & 2;
            uint32_t size = 0;
            if (Transfer(fd, &size, sizeof(size), false) && size <= 65536) {
                std::string bytes(size, '\0');
                if (!Transfer(fd, bytes.data(), size, false) || !policy_.ParseFromString(bytes)) monitor_ = false;
            } else monitor_ = false;
        }
        close(fd);
        hello_ = hello;
        __android_log_print(ANDROID_LOG_DEBUG, kTag,
                            "selected=%d monitor=%d policy=%zu uid=%d package=%s",
                            selected_, monitor_,
                            policy_.ByteSizeLong(), hello.uid, hello.package);
    }
    void postAppSpecialize(const zygisk::AppSpecializeArgs*) override {
        if (fuse_requested_) {
            fuse_installed_ = yg::InstallFuseFixer(
                api_, fuse_rules_, true, fuse_fixer_enabled_, app_data_);
            __android_log_print(
                fuse_installed_ ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, kTag,
                "FuseHooks pid=%d package=%s fixer=%d scheduled=%d", getpid(),
                hello_.package, fuse_fixer_enabled_, fuse_installed_);
            if (!fuse_installed_) {
                api_->setOption(zygisk::Option::DLCLOSE_MODULE_LIBRARY);
            }
            return;
        }
        uint8_t result = 0;
        if (selected_) {
        // Create this socket after specialization: its label belongs to the app,
        // unlike a pre-specialization companion socket which SELinux rejects here.
        const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        const sockaddr_un address = Address(hello_);
        if (listener >= 0 && bind(listener, reinterpret_cast<const sockaddr*>(&address), AddressSize(address)) == 0 &&
            listen(listener, 1) == 0) {
            pollfd ready{listener, POLLIN, 0};
            if (poll(&ready, 1, 3500) > 0) {
                const int peer = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
                if (peer >= 0) {
                    Timeout(peer);
                    ucred cred{};
                    socklen_t length = sizeof(cred);
                    if (getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &cred, &length) == 0 && cred.uid == 0) Transfer(peer, &result, 1, false);
                    close(peer);
                }
            }
        }
        if (listener >= 0) close(listener);
        __android_log_print(result ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, kTag,
                            "pid=%d isolation=%s", getpid(), result ? "committed" : "failed");
        }
        const bool monitor_install = monitor_ ||
            (result && (policy_.published_dirs_size() || policy_.redirect_hidden_dirs()));
        const bool monitor_installed = monitor_install &&
            yg::InstallMonitorHooks(api_, env_, app_data_.c_str(), hello_.uid, hello_.starttime,
                                    result != 0, policy_, monitor_);
        if (policy_.redirect_hidden_dirs()) {
            __android_log_print(ANDROID_LOG_INFO, kTag,
                                "pid=%d redirect_hidden_dirs=1 result=%d installed=%d",
                                getpid(), result, monitor_installed ? 1 : 0);
        }
        const bool provider_requested = selected_;
        // BinderProxy registers transactNative while the Android runtime
        // initializes. Installing after specialization replaces the live JNI
        // entry instead of the temporary one present during pre-specialize.
        provider_installed_ = provider_requested &&
            yg::InstallProviderHooks(api_, env_, hello_.uid, policy_);
        const bool provider_installed = provider_installed_;
        if (provider_requested && !provider_installed) {
            __android_log_print(ANDROID_LOG_ERROR, kTag,
                                "provider policy unavailable; isolation=%s",
                                result ? "committed" : "failed");
        }
        if (!monitor_installed && !provider_installed) {
            api_->setOption(zygisk::Option::DLCLOSE_MODULE_LIBRARY);
        }
    }
private:
    zygisk::Api* api_ = nullptr;
    JNIEnv* env_ = nullptr;
    bool selected_ = false;
    bool provider_installed_ = false;
    bool fuse_requested_ = false;
    bool fuse_fixer_enabled_ = false;
    bool fuse_installed_ = false;
    Hello hello_;
    bool monitor_ = false;
    std::string app_data_;
    FusePolicySet fuse_rules_;
    pkg::IsolationPolicy policy_;
};

void Companion(int fd) {
    Timeout(fd);
    Hello hello;
    ucred cred{};
    socklen_t length = sizeof(cred);
    if (!Transfer(fd, &hello, sizeof(hello), false) ||
        !memchr(hello.package, 0, sizeof(hello.package)) ||
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &length) < 0) return;
    if (hello.magic == kFuseConfigMagic) {
        FusePolicySet rules;
        bool enabled = false;
        const bool configured = yg::IsMediaProviderPackage(hello.package) &&
                                ReadFuseFixerConfiguration(&rules, &enabled);
        std::string bytes;
        uint8_t selected = configured && enabled ? 1 : 0;
        if (selected && !SerializeFuseConfiguration(rules, &bytes)) {
            selected = 0;
            bytes.clear();
        }
        uint32_t size = static_cast<uint32_t>(bytes.size());
        Transfer(fd, &selected, 1, true);
        if (selected) {
            Transfer(fd, &size, sizeof(size), true);
            Transfer(fd, const_cast<char*>(bytes.data()), bytes.size(), true);
        }
        close(fd);
        return;
    }
    if (hello.magic != kHelloMagic || cred.pid != hello.pid) {
        close(fd);
        return;
    }
    pkg::IsolationPolicy policy;
    std::string stat, error;
    yg::core::procfs::ProcessIdentity parent;
    if (!yg::posix::ReadSmallFile("/proc/" + std::to_string(hello.pid) + "/stat", stat, error)) return;
    const size_t end = stat.rfind(')');
    if (end == std::string::npos) return;
    std::istringstream fields(stat.substr(end + 1));
    char state;
    int parent_pid = 0;
    if (!(fields >> state >> parent_pid) || !yg::posix::ReadProcessIdentity(parent_pid, parent)) return;
    const bool isolate = Select(hello, policy);
    __android_log_print(ANDROID_LOG_DEBUG, kTag,
                        "rule uid=%d package=%s isolate=%d",
                        hello.uid, hello.package, isolate);
    if (!isolate) { policy.set_package_name(hello.package); policy.set_user_id(hello.uid / 100000); }
    policy.clear_published_dirs();
    std::vector<pkg::ManagerRule> policies;
    if (isolate && yg::posix::LoadStoredRules("/data/adb/storage-isolation", policies, error)) {
        for (const auto& consumer : policies) if (consumer.policy().user_id() == policy.user_id()) {
            for (const auto& share : consumer.policy().shared_folders()) if (share.owner_package() == policy.package_name()) policy.add_published_dirs(share.source_dir());
        }
    }
    const bool monitor = access("/data/adb/storage-isolation/monitor.enabled", F_OK) == 0;
    uint8_t selected = (isolate ? 1 : 0) | (monitor ? 2 : 0);
    const std::string bytes = policy.SerializeAsString();
    uint32_t size = bytes.size();
    if (!Transfer(fd, &selected, 1, true) || !Transfer(fd, &size, sizeof(size), true) ||
        !Transfer(fd, const_cast<char*>(bytes.data()), bytes.size(), true) || !isolate) return;
    const sockaddr_un address = Address(hello);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    int channel = -1;
    while (std::chrono::steady_clock::now() < deadline) {
        const int attempt = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (attempt < 0) return;
        if (connect(attempt, reinterpret_cast<const sockaddr*>(&address), AddressSize(address)) == 0) { channel = attempt; break; }
        const int connect_error = errno;
        close(attempt);
        if (connect_error != ECONNREFUSED && connect_error != ENOENT) {
            __android_log_print(ANDROID_LOG_WARN, kTag,
                                "companion connect failed pid=%d errno=%d (%s)",
                                hello.pid, connect_error, strerror(connect_error));
            break;
        }
        usleep(10000);
    }
    if (channel < 0) return;
    Timeout(channel);
    yg::core::procfs::ProcessIdentity current;
    uint8_t result = 0;
    length = sizeof(cred);
    if (getsockopt(channel, SOL_SOCKET, SO_PEERCRED, &cred, &length) == 0 && cred.pid == hello.pid && cred.uid == static_cast<uid_t>(hello.uid) &&
        yg::posix::ReadProcessIdentity(hello.pid, current) && current.uid == hello.uid &&
        current.starttime == hello.starttime && current.ns_inode != parent.ns_inode) {
        const int lock = open("/data/adb/storage-isolation/zygisk.lock", O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lock >= 0 && flock(lock, LOCK_EX) == 0) {
            yg::posix::MountServiceConfig config;
            config.worker_path = "/data/adb/modules/yg_storage_isolation/bin/mount-worker";
            config.worker_timeout_seconds = 5;
            yg::posix::MountService service(config);
            pkg::ApplyIsolationRequest request;
            *request.mutable_policy() = policy;
            request.set_target_pid(hello.pid);
            const auto applied = service.Apply(request, &current);
            result = applied.state() == pkg::TRANSACTION_COMMITTED;
            __android_log_print(result ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, kTag,
                "target=%d result=%d error=%s", hello.pid, result, applied.error().c_str());
        }
        if (lock >= 0) close(lock);
    }
    Transfer(channel, &result, 1, true);
    close(channel);
}
}  // namespace
REGISTER_ZYGISK_MODULE(Module)
REGISTER_ZYGISK_COMPANION(Companion)
