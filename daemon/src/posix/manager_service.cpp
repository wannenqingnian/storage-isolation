// SPDX-License-Identifier: Apache-2.0
#include "posix/manager_service.h"
#include "posix/isolation_stats.h"
#include "posix/file_service.h"
#include "posix/policy_store.h"
#include "posix/mount_ops.h"
#include "posix/paths.h"
#include "posix/settings_store.h"
#include "core/export_rules.h"
#include "core/policy.h"
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <set>
#include <sstream>
#include <iomanip>

namespace yg {
namespace posix {
namespace pkg = storage_isolation::v1;
namespace {
class Fd {
public:
    explicit Fd(int fd) : value(fd) {}
    ~Fd() { if (value >= 0) close(value); }
    int value;
};

int OpenDirectory(const std::string& raw_path) {
    std::string path = raw_path;
    static constexpr const char kUserZero[] = "/data/user/0/";
    if (path.rfind(kUserZero, 0) == 0) {
        struct stat st{};
        if (lstat("/data/user/0", &st) == 0 && S_ISLNK(st.st_mode)) {
            path = std::string("/data/data/") + path.substr(sizeof(kUserZero) - 1);
        }
    }
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    size_t start = 1;
    while (fd >= 0 && start < path.size()) {
        const size_t end = path.find('/', start);
        const std::string name = path.substr(start, end - start);
        const int next = openat(fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int saved = errno;
        close(fd);
        fd = next;
        errno = saved;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return fd;
}

std::string ValidateRule(const pkg::ManagerRule& rule) {
    if (rule.uid() < 0 || rule.uid() % 100000 < 10000 || rule.uid() % 100000 >= 20000 ||
        rule.policy().user_id() != rule.uid() / 100000) return "invalid rule UID/user";
    if (rule.policy().whitelist_dirs_size() > 128) return "too many whitelist directories";
    const std::string error = core::ValidatePolicy(rule.policy());
    if (!error.empty()) return error;
    std::set<std::string> unique;
    for (const auto& dir : rule.policy().whitelist_dirs()) if (!unique.insert(dir).second) return "duplicate whitelist directory";
    return {};
}

bool ReadRules(const std::string& root, pkg::ManagerRules& result, std::string& error) {
    result.Clear();
    Fd dir(OpenDirectory(root));
    if (dir.value < 0) { error = "cannot open daemon data root"; return false; }
    Fd fd(openat(dir.value, "zygisk.rules", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (fd.value < 0 && errno != ENOENT) { error = "cannot open rules safely"; return false; }
    std::string raw;
    if (fd.value >= 0) {
        struct stat st{};
        if (fstat(fd.value, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > 65536 || st.st_uid != 0 || (st.st_mode & 0022)) {
            error = "rules must be a root-owned, non-writable regular file of at most 64 KiB";
            return false;
        }
        char buffer[4096];
        while (true) {
            const ssize_t n = read(fd.value, buffer, sizeof(buffer));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) { error = "cannot read rules"; return false; }
            if (!n) break;
            raw.append(buffer, static_cast<size_t>(n));
            if (raw.size() > 65536) { error = "rule file grew beyond limit"; return false; }
        }
    }
    result.set_raw(raw);
    std::vector<pkg::ManagerRule> parsed;
    if (!core::ParseStoredRules(raw, parsed, error)) return false;
    std::string line;
    for (const auto& rule : parsed) {
        error = ValidateRule(rule);
        if (!error.empty()) return false;
        *result.add_rules() = rule;
    }
    struct stat st{};
    const std::string module = "/data/adb/modules/yg_storage_isolation";
    result.set_module_installed(stat((module + "/module.prop").c_str(), &st) == 0);
    result.set_module_disabled(access((module + "/disable").c_str(), F_OK) == 0);
    std::string contents, ignored;
    if (ReadSmallFile(module + "/module.prop", contents, ignored)) {
        std::istringstream props(contents);
        while (std::getline(props, line)) if (line.rfind("version=", 0) == 0) result.set_module_version(line.substr(8, 128));
    }
    return true;
}

bool SaveRules(const std::string& root, const pkg::ManagerSaveRules& request, pkg::ManagerRules& result,
               std::string& error) {
    pkg::ManagerRules current;
    if (!ReadRules(root, current, error)) return false;
    if (request.expected_raw() != current.raw()) { error = "rules changed; refresh before saving"; return false; }
    if (request.rules_size() > 256) { error = "too many rules"; return false; }
    std::string text;
    std::set<std::pair<int, std::string>> seen;
    for (const auto& rule : request.rules()) {
        error = ValidateRule(rule);
        if (!error.empty()) return false;
        if (!seen.emplace(rule.uid(), rule.policy().package_name()).second) { error = "duplicate rule"; return false; }
        if (rule.disabled()) {
            text += "#yg-disabled " + std::to_string(rule.uid()) + " " + core::EncodeExtendedPolicy(rule.policy()) + "\n";
            continue;
        }
        text += std::to_string(rule.uid()) + " " + rule.policy().package_name();
        for (const auto& dir : rule.policy().whitelist_dirs()) {
            if (dir.find_first_of(" \t\"") == std::string::npos) text += " " + dir;
            else { std::ostringstream quoted; quoted << std::quoted(dir); text += " " + quoted.str(); }
        }
        text += '\n';
        pkg::IsolationPolicy basic;
        basic.set_package_name(rule.policy().package_name()); basic.set_user_id(rule.policy().user_id());
        *basic.mutable_whitelist_dirs() = rule.policy().whitelist_dirs();
        if (basic.SerializeAsString() != rule.policy().SerializeAsString()) text += "#yg-policy " + core::EncodeExtendedPolicy(rule.policy()) + "\n";
    }
    if (text.size() > 65536) { error = "rule file exceeds 64 KiB"; return false; }
    std::vector<pkg::ManagerRule> verified;
    if (!core::ParseStoredRules(text, verified, error)) return false;
    Fd directory(OpenDirectory(root));
    if (directory.value < 0) { error = "cannot open rules directory"; return false; }
    const std::string temp = ".zygisk-rules-" + std::to_string(getpid());
    Fd fd(openat(directory.value, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (fd.value < 0) { error = "cannot create rule transaction"; return false; }
    size_t offset = 0;
    while (offset < text.size()) {
        const ssize_t n = write(fd.value, text.data() + offset, text.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += static_cast<size_t>(n);
    }
    const bool ok = offset == text.size() && fchown(fd.value, 0, 0) == 0 && fsync(fd.value) == 0 &&
        renameat(directory.value, temp.c_str(), directory.value, "zygisk.rules") == 0;
    if (!ok) { unlinkat(directory.value, temp.c_str(), 0); error = "cannot commit rule transaction"; return false; }
    fsync(directory.value);
    return ReadRules(root, result, error);
}

bool Files(const std::string& root, const pkg::ManagerFileRequest& request, pkg::ManagerFiles& result, std::string& error) {
    if (request.offset() > 16384 || request.preview_offset() > INT64_MAX || request.preview_length() > 65536 || request.user_id() < 0 || request.user_id() > 21474 ||
        (!request.shared_storage() && !core::ValidatePackageName(request.package_name()).empty()) ||
        (!request.relative_path().empty() && !core::IsExportPath(request.relative_path(), false))) {
        error = "invalid file browser path";
        return false;
    }
    std::string base, relative;
    if (!ResolveManagerFile(root, request, false, base, relative, error)) return false;
    const std::string path = base + (relative.empty() ? "" : "/" + relative);
    if (request.preview()) {
        if (request.relative_path().empty()) { error = "preview requires a file"; return false; }
        const size_t slash = path.rfind('/');
        Fd parent(OpenDirectory(path.substr(0, slash)));
        Fd file(parent.value < 0 ? -1 : openat(parent.value, path.substr(slash + 1).c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
        struct stat st{};
        if (file.value < 0 || fstat(file.value, &st) < 0 || !S_ISREG(st.st_mode)) { error = "file is unavailable or not regular"; return false; }
        char data[65536];
        const size_t limit = request.preview_length() ? request.preview_length() : sizeof(data);
        std::string contents;
        while (contents.size() < limit) {
            const uint64_t offset = request.preview_offset() + contents.size();
            if (offset > INT64_MAX) break;
            const ssize_t n = pread(file.value, data, limit - contents.size(), static_cast<off_t>(offset));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) { error = "cannot preview file"; return false; }
            if (!n) break;
            contents.append(data, static_cast<size_t>(n));
        }
        result.set_preview(contents);
        result.set_preview_size(st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0);
        result.set_truncated(result.preview_size() > request.preview_offset() + contents.size());
        return true;
    }
    Fd directory(OpenDirectory(path));
    if (directory.value < 0) { error = "directory is unavailable"; return false; }
    DIR* dir = fdopendir(fcntl(directory.value, F_DUPFD_CLOEXEC, 0));
    if (!dir) { error = "cannot list directory"; return false; }
    uint32_t index = 0;
    while (const dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == ".." || !core::IsExportPath(name, false)) continue;
        if (index++ < request.offset()) continue;
        if (result.entries_size() >= 128) { result.set_has_more(true); break; }
        struct stat st{};
        if (fstatat(directory.value, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) continue;
        auto* item = result.add_entries();
        item->set_name(name);
        item->set_directory(S_ISDIR(st.st_mode));
        item->set_symlink(S_ISLNK(st.st_mode));
        item->set_size(st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0);
        item->set_modified_ms(static_cast<int64_t>(st.st_mtime) * 1000);
    }
    closedir(dir);
    return true;
}

pkg::ManagerRuntime Runtime(const std::string& root) {
    pkg::ManagerRuntime result;
    uint64_t count = 0;
    if (ReadIsolationCount(root, count)) result.set_successful_isolations(count);
    DIR* proc = opendir("/proc");
    if (!proc) return result;
    while (const dirent* entry = readdir(proc)) {
        char* end = nullptr;
        const long pid = strtol(entry->d_name, &end, 10);
        if (!*entry->d_name || *end || pid <= 0 || pid > INT32_MAX) continue;
        core::procfs::ProcessIdentity identity;
        if (!ReadProcessIdentity(static_cast<int32_t>(pid), identity) || identity.uid < 0 ||
            identity.uid % 100000 < 10000 || identity.uid % 100000 >= 20000) continue;
        const std::string package = identity.command.substr(0, identity.command.find(':'));
        if (!core::ValidatePackageName(package).empty()) continue;
        if (result.processes_size() >= 512) { result.set_truncated(true); break; }
        auto* item = result.add_processes();
        item->set_pid(identity.pid);
        item->set_uid(identity.uid);
        item->set_package_name(package);
        const int user = identity.uid / 100000;
        struct stat expected{}, actual{};
        const std::string isolated = core::IsolationDirFor(root, StoredPolicy(root, user, package));
        const std::string view = "/proc/" + std::to_string(pid) + "/root/storage/emulated/" + std::to_string(user);
        item->set_isolated(stat(isolated.c_str(), &expected) == 0 && stat(view.c_str(), &actual) == 0 &&
            expected.st_ino == actual.st_ino && expected.st_dev == actual.st_dev);
    }
    closedir(proc);
    return result;
}
}  // namespace

void RegisterManagerHandlers(core::Dispatcher& dispatcher, const std::string& data_root, int manager_uid) {
    RegisterFileHandlers(dispatcher, data_root);
    for (const auto type : {pkg::MSG_MANAGER_SETTINGS, pkg::MSG_MANAGER_SAVE_SETTINGS}) dispatcher.Register(type, [data_root, manager_uid, type](const pkg::Envelope& request, pkg::Envelope& out) {
        pkg::ManagerSettings settings; std::string error; bool ok = false;
        if (type == pkg::MSG_MANAGER_SETTINGS) ok = request.payload().empty() && ReadSettings(data_root, settings, error);
        else if (!settings.ParseFromString(request.payload())) error = "malformed settings";
        else {
            settings.set_manager_uid(manager_uid);
            if (settings.start_at_boot() && !SettingsManagerInstalled(settings)) error = "manager installation UID cannot be verified";
            else ok = WriteSettings(data_root, settings, error);
        }
        out = ok ? core::MakeResponse(request, type, pkg::STATUS_OK, settings) : core::MakeResponse(request, type, pkg::STATUS_BAD_REQUEST, error.empty() ? "invalid settings request" : error);
        return true;
    });
    dispatcher.Register(pkg::MSG_MANAGER_PREPARE_STORAGE, [data_root](const pkg::Envelope& request, pkg::Envelope& out) {
        pkg::ManagerFileRequest scope;
        pkg::ManagerFilePlan result;
        std::string error;
        if (!scope.ParseFromString(request.payload()) || scope.shared_storage() || scope.has_storage_location() ||
            !scope.relative_path().empty() || scope.user_id() < 0 || scope.user_id() > 21474 || !core::ValidatePackageName(scope.package_name()).empty()) error = "invalid app storage request";
        else {
            Fd app(OpenDirectory("/data/user/" + std::to_string(scope.user_id()) + "/" + scope.package_name()));
            struct stat st{};
            std::vector<pkg::ManagerRule> rules;
            if (app.value < 0 || fstat(app.value, &st) < 0 || st.st_uid / 100000 != static_cast<uid_t>(scope.user_id()) || st.st_uid % 100000 < 10000 || st.st_uid % 100000 >= 20000) error = "installed app data is unavailable";
            else if (LoadStoredRules(data_root, rules, error)) {
                pkg::IsolationPolicy policy; policy.set_package_name(scope.package_name()); policy.set_user_id(scope.user_id());
                for (const auto& rule : rules) if (rule.policy().package_name() == scope.package_name() && rule.policy().user_id() == scope.user_id()) policy = rule.policy();
                result.set_ok(MakeAppStorage(data_root, policy, st.st_uid, st.st_uid, error));
                result.set_committed(result.ok()); result.set_target_path(core::IsolationDirFor(data_root, policy));
            }
        }
        result.set_error(error); out = core::MakeResponse(request, request.type(), pkg::STATUS_OK, result); return true;
    });
    for (const auto type : {pkg::MSG_MANAGER_RULES, pkg::MSG_MANAGER_SAVE_RULES, pkg::MSG_MANAGER_FILES, pkg::MSG_MANAGER_RUNTIME}) {
        dispatcher.Register(type, [data_root, type](const pkg::Envelope& request, pkg::Envelope& out) {
            std::string error;
            bool ok = false;
            if (type == pkg::MSG_MANAGER_FILES) {
                pkg::ManagerFileRequest parsed;
                pkg::ManagerFiles result;
                if (!parsed.ParseFromString(request.payload())) error = "malformed file request";
                else ok = Files(data_root, parsed, result, error);
                if (ok) out = core::MakeResponse(request, type, pkg::STATUS_OK, result);
            } else if (type == pkg::MSG_MANAGER_RUNTIME) {
                if (!request.payload().empty()) error = "runtime request must be empty";
                else { out = core::MakeResponse(request, type, pkg::STATUS_OK, Runtime(data_root)); ok = true; }
            } else {
                pkg::ManagerRules result;
                if (type == pkg::MSG_MANAGER_SAVE_RULES) {
                    pkg::ManagerSaveRules parsed;
                    if (!parsed.ParseFromString(request.payload())) error = "malformed save request";
                    else ok = SaveRules(data_root, parsed, result, error);
                } else if (!request.payload().empty()) error = "rules request must be empty";
                else ok = ReadRules(data_root, result, error);
                if (ok) out = core::MakeResponse(request, type, pkg::STATUS_OK, result);
            }
            if (!ok) out = core::MakeResponse(request, type, pkg::STATUS_BAD_REQUEST, error);
            return true;
        });
    }
}
}  // namespace posix
}  // namespace yg
