// SPDX-License-Identifier: Apache-2.0
#ifndef YG_SETTINGS_STORE_H
#define YG_SETTINGS_STORE_H
#include "posix/mount_ops.h"
#include "core/export_rules.h"
#include "core/monitor.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
namespace yg { namespace posix {
inline std::string ValidateSettings(const storage_isolation::v1::ManagerSettings& settings) {
    if (settings.ByteSizeLong() > 1024 * 1024 || settings.manager_uid() < 0) return "invalid settings size or manager UID";
    if (settings.theme_mode() < 0 || settings.theme_mode() > 3 ||
        settings.language_mode() < 0 || settings.language_mode() > 2 ||
        settings.update_channel() < 0 || settings.update_channel() > 1) return "invalid presentation setting";
    if (!(settings.ui_scale() == 0.0f ||
          (settings.ui_scale() >= 0.75f && settings.ui_scale() <= 1.5f))) return "invalid UI scale";
    if (settings.restore_export() || settings.export_config().rules_size()) {
        const auto error = core::ValidateExportConfig(settings.export_config()); if (!error.empty()) return error;
    }
    if (settings.restore_monitor() || settings.monitor_config().roots_size()) return core::ValidateMonitorConfig(settings.monitor_config());
    return {};
}
inline bool ReadSettings(const std::string& root, storage_isolation::v1::ManagerSettings& settings, std::string& error) {
    settings.Clear();
    const int dir = OpenDirectorySafely(root);
    if (dir < 0) { error = "settings directory unavailable"; return false; }
    const int fd = openat(dir, "manager-settings.pb", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    close(dir);
    if (fd < 0) { if (errno == ENOENT) return true; error = "cannot read settings safely"; return false; }
    struct stat st{};
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 0022) && st.st_size <= 1024 * 1024;
    std::string bytes;
    char buffer[4096];
    while (ok) {
        const ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (n < 0) ok = false; break; }
        bytes.append(buffer, n); if (bytes.size() > 1024 * 1024) ok = false;
    }
    close(fd);
    if (!ok || !settings.ParseFromString(bytes)) { error = "unsafe or malformed root settings"; return false; }
    error = ValidateSettings(settings); return error.empty();
}
inline bool WriteSettings(const std::string& root, const storage_isolation::v1::ManagerSettings& settings, std::string& error) {
    error = ValidateSettings(settings); if (!error.empty()) return false;
    const int dir = OpenDirectorySafely(root);
    struct stat st{};
    if (dir < 0) { error = "settings directory unavailable"; return false; }
    if (fstat(dir, &st) < 0 || st.st_uid != 0 || (st.st_mode & 0022)) { close(dir); error = "unsafe root settings directory"; return false; }
    const auto temp = "manager-settings." + std::to_string(getpid()) + ".tmp";
    const int fd = openat(dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { close(dir); error = "cannot stage root settings"; return false; }
    const auto bytes = settings.SerializeAsString();
    size_t offset = 0;
    bool ok = true;
    while (offset < bytes.size()) {
        const auto n = write(fd, bytes.data() + offset, bytes.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        offset += n;
    }
    if (ok) ok = fsync(fd) == 0;
    close(fd);
    if (ok) ok = renameat(dir, temp.c_str(), dir, "manager-settings.pb") == 0 && fsync(dir) == 0;
    if (!ok) { unlinkat(dir, temp.c_str(), 0); error = "cannot commit root settings"; }
    close(dir); return ok;
}
inline bool SettingsManagerInstalled(const storage_isolation::v1::ManagerSettings& settings) {
    const auto uid = settings.manager_uid();
    if (uid % 100000 < 10000 || uid % 100000 >= 20000) return false;
    const auto user = uid / 100000;
    const auto suffix = std::to_string(user) + "/com.yg.storageisolation";
    int fd = OpenDirectorySafely("/data/user_de/" + suffix);
    if (fd < 0 && user == 0) fd = OpenDirectorySafely("/data/data/com.yg.storageisolation");
    if (fd < 0) fd = OpenDirectorySafely("/data/user/" + suffix);
    struct stat st{}; const bool ok = fd >= 0 && fstat(fd, &st) == 0 && st.st_uid == static_cast<uid_t>(uid);
    if (fd >= 0) close(fd); return ok;
}
} }
#endif
