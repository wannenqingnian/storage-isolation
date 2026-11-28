// SPDX-License-Identifier: Apache-2.0
#include "posix/mount_ops.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <sstream>

namespace yg {
namespace posix {

namespace {

std::string ErrnoMessage(const char* what) {
    return std::string(what) + ": " + strerror(errno);
}

}  // namespace

std::string CanonicalUserZeroPath(const std::string& path) {
    static constexpr const char kUserZero[] = "/data/user/0/";
    if (path.rfind(kUserZero, 0) != 0) return path;
    struct stat st{};
    if (lstat("/data/user/0", &st) == 0 && S_ISLNK(st.st_mode)) {
        return std::string("/data/data/") + path.substr(sizeof(kUserZero) - 1);
    }
    return path;
}

int OpenDirectorySafely(const std::string& raw_path) {
    const std::string path = CanonicalUserZeroPath(raw_path);
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    size_t start = 1;
    while (fd >= 0 && start < path.size()) {
        const size_t end = path.find('/', start);
        const auto part = path.substr(start, end - start);
        const int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd); fd = next;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return fd;
}

bool MakeAppStorage(const std::string& data_root, const storage_isolation::v1::IsolationPolicy& policy,
                    uid_t uid, gid_t gid, std::string& error,
                    const std::vector<std::string>& expanded_dirs) {
    namespace pkg = storage_isolation::v1;
    const auto root = CanonicalUserZeroPath(core::IsolationDirFor(data_root, policy));
    const auto app = CanonicalUserZeroPath("/data/user/" + std::to_string(policy.user_id()) + "/" + policy.package_name());
    std::string context;
    const int app_fd = OpenDirectorySafely(app);
    if (app_fd >= 0) {
        struct stat st{};
        char label[512];
        const ssize_t length = fgetxattr(app_fd, "security.selinux", label, sizeof(label));
        const bool owner = fstat(app_fd, &st) == 0 && st.st_uid == uid;
        if (length > 0 && length < static_cast<ssize_t>(sizeof(label))) context.assign(label, length);
        close(app_fd);
        if (!owner) { error = "package data UID does not match target"; return false; }
    }
    std::string owned_prefix = root;
    if (policy.storage_location() == pkg::STORAGE_LOCATION_APP_DATA || policy.storage_location() == pkg::STORAGE_LOCATION_APP_CACHE) owned_prefix = app;
    if (policy.storage_location() == pkg::STORAGE_LOCATION_EXTERNAL_DATA) owned_prefix = "/data/media/" + std::to_string(policy.user_id()) + "/Android/data/" + policy.package_name();
    const auto create = [&](const std::string& path) {
        int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        std::string built;
        size_t start = 1;
        while (fd >= 0 && start < path.size()) {
            const size_t end = path.find('/', start);
            const auto part = path.substr(start, end - start);
            built += "/" + part;
            int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            bool made = false;
            if (next < 0 && errno == ENOENT && mkdirat(fd, part.c_str(), 0700) == 0) {
                made = true; next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            }
            close(fd); fd = next;
            const bool owned = built == owned_prefix || (built.size() > owned_prefix.size() && built.compare(0, owned_prefix.size() + 1, owned_prefix + "/") == 0);
            if (fd >= 0 && made && owned && (fchown(fd, uid, gid) < 0 || (!context.empty() && fsetxattr(fd, "security.selinux", context.data(), context.size(), 0) < 0))) { close(fd); return false; }
            if (end == std::string::npos) break;
            start = end + 1;
        }
        if (fd < 0) return false;
        close(fd); return true;
    };
    if (!create(root)) { error = ErrnoMessage("cannot safely prepare isolated storage"); return false; }
    for (const auto& dir : policy.whitelist_dirs()) {
        if (dir.empty() || dir.front() == '!' || core::HasPathWildcard(dir)) continue;
        if (!create(root + "/" + dir)) { error = "cannot safely create accessible directory"; return false; }
    }
    for (const auto& dir : policy.readonly_dirs()) {
        if (core::HasPathWildcard(dir)) continue;
        if (!create(root + "/" + dir)) { error = "cannot safely create readonly directory"; return false; }
    }
    for (const auto& dir : expanded_dirs) {
        if (!create(root + "/" + dir)) { error = "cannot safely create expanded directory"; return false; }
    }
    for (const auto& share : policy.shared_folders()) if (!create(root + "/" + share.target_dir())) { error = "cannot safely create shared target"; return false; }
    for (const auto& mapping : policy.path_mappings()) if (!create(root + "/" + mapping.request_path())) { error = "cannot safely create mapping target"; return false; }
    for (const auto& dir : policy.published_dirs()) if (!create(root + "/" + dir)) { error = "cannot safely create published directory"; return false; }
    const int dir = OpenDirectorySafely(root);
    if (dir < 0) { error = "isolated directory disappeared"; return false; }
    if (fchown(dir, uid, gid) < 0) { close(dir); error = "cannot assign isolated storage to app"; return false; }
    int marker = openat(dir, ".nomedia", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (marker < 0 && errno == EEXIST) marker = openat(dir, ".nomedia", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st{};
    const bool ok = marker >= 0 && fstat(marker, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 && fchown(marker, uid, gid) == 0;
    if (marker >= 0) close(marker);
    close(dir);
    if (!ok) error = "cannot safely create .nomedia marker";
    return ok;
}

bool BindMount(const std::string& source, const std::string& target, bool recursive,
               std::string& out_error) {
    unsigned long flags = MS_BIND;
    if (recursive) {
        flags |= MS_REC;
    }
    if (mount(source.c_str(), target.c_str(), nullptr, flags, nullptr) != 0) {
        out_error = ErrnoMessage(("bind mount " + source + " -> " + target).c_str());
        return false;
    }
    return true;
}

bool MakeSlave(const std::string& target, std::string& out_error) {
    if (mount(nullptr, target.c_str(), nullptr, MS_REC | MS_SLAVE, nullptr) != 0) {
        out_error = ErrnoMessage(("MS_SLAVE " + target).c_str());
        return false;
    }
    return true;
}

bool MakePrivate(const std::string& target, std::string& out_error) {
    if (mount(nullptr, target.c_str(), nullptr, MS_REC | MS_PRIVATE, nullptr) != 0) {
        out_error = ErrnoMessage(("MS_PRIVATE " + target).c_str());
        return false;
    }
    return true;
}

bool LazyUnmount(const std::string& target, std::string& out_error) {
    if (umount2(target.c_str(), MNT_DETACH) != 0) {
        // ENOENT-style outcomes after a detach are acceptable: the mount is
        // already gone.
        if (errno == EINVAL || errno == ENOENT) {
            return true;
        }
        out_error = ErrnoMessage(("umount2 " + target).c_str());
        return false;
    }
    return true;
}

bool Mkdirs(const std::string& path, mode_t mode, std::string& out_error) {
    std::string built;
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] != '/' || i == 0) {
            built.push_back(path[i]);
            continue;
        }
        if (!built.empty()) {
            if (mkdir(built.c_str(), mode) != 0 && errno != EEXIST) {
                out_error = ErrnoMessage(("mkdir " + built).c_str());
                return false;
            }
        }
        built.push_back('/');
    }
    if (!built.empty()) {
        if (mkdir(built.c_str(), mode) != 0 && errno != EEXIST) {
            // The final component may exist as a file; EEXIST is fine.
            struct stat st;
            if (stat(built.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                out_error = ErrnoMessage(("mkdir " + built).c_str());
                return false;
            }
        }
    }
    return true;
}

bool Chown(const std::string& path, uid_t uid, gid_t gid, std::string& out_error) {
    if (chown(path.c_str(), uid, gid) != 0) {
        out_error = ErrnoMessage(("chown " + path).c_str());
        return false;
    }
    return true;
}

bool JoinMountNamespace(int32_t pid, std::string& out_error) {
    const std::string ns_path = "/proc/" + std::to_string(pid) + "/ns/mnt";
    const int fd = open(ns_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        out_error = ErrnoMessage(("open " + ns_path).c_str());
        return false;
    }
    const int result = setns(fd, CLONE_NEWNS);
    const int saved_errno = errno;
    close(fd);
    if (result != 0) {
        errno = saved_errno;
        out_error = ErrnoMessage(("setns " + ns_path).c_str());
        return false;
    }
    return true;
}

bool ReadSmallFile(const std::string& path, std::string& out_content,
                   std::string& out_error) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        out_error = "cannot open " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    out_content = buffer.str();
    if (out_content.size() > (1u << 20)) {
        out_error = "file too large: " + path;
        return false;
    }
    return true;
}

bool WriteSmallFileAtomic(const std::string& path, const std::string& content,
                          std::string& out_error) {
    const std::string temp = path + ".tmp";
    {
        std::ofstream file(temp, std::ios::trunc | std::ios::binary);
        if (!file.is_open()) {
            out_error = "cannot create " + temp;
            return false;
        }
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!file.good()) {
            out_error = "short write to " + temp;
            return false;
        }
    }
    if (rename(temp.c_str(), path.c_str()) != 0) {
        out_error = ErrnoMessage(("rename " + temp).c_str());
        return false;
    }
    return true;
}

bool RemoveFile(const std::string& path, std::string& out_error) {
    if (unlink(path.c_str()) != 0 && errno != ENOENT) {
        out_error = ErrnoMessage(("unlink " + path).c_str());
        return false;
    }
    return true;
}

bool ReadProcessIdentity(int32_t pid, core::procfs::ProcessIdentity& out_identity) {
    out_identity = core::procfs::ProcessIdentity{};
    out_identity.pid = pid;

    const std::string prefix = "/proc/" + std::to_string(pid);
    std::string content;
    std::string error;

    if (!ReadSmallFile(prefix + "/stat", content, error)) {
        return false;
    }
    if (!core::procfs::ParseStatStartTime(content, out_identity.starttime)) {
        return false;
    }

    if (ReadSmallFile(prefix + "/cmdline", content, error)) {
        core::procfs::ParseCmdlineFirst(content, out_identity.command);
    }

    if (ReadSmallFile(prefix + "/status", content, error)) {
        core::procfs::ParseStatusUidGid(content, out_identity.uid, out_identity.gid);
    }

    char link_target[256];
    const ssize_t length =
        readlink((prefix + "/ns/mnt").c_str(), link_target, sizeof(link_target) - 1);
    if (length <= 0) {
        return false;
    }
    link_target[length] = '\0';
    return core::procfs::ParseNsInode(
        std::string(link_target, static_cast<size_t>(length)), out_identity.ns_inode);
}

}  // namespace posix
}  // namespace yg
