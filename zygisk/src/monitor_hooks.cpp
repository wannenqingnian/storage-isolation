// SPDX-License-Identifier: Apache-2.0
#include "monitor_hooks.h"
#include "hidden_redirect.h"
#include "core/app_operation.h"
#include "core/monitor.h"
#include "core/policy.h"
#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <jni.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <set>
#include <string>
#include <utility>

namespace yg {
namespace {
int queue_fd = -1;
int app_uid = 0;
uint64_t process_start = 0;
bool app_isolated = false;
bool has_published_dirs = false;
bool redirect_hidden_dirs = false;
char cached_public_root[32]{};
size_t cached_public_root_len = 0;
std::string cached_isolation_dir;
storage_isolation::v1::IsolationPolicy app_policy;
jclass errno_exception_class = nullptr;
jfieldID errno_field_id = nullptr;
thread_local bool inside = false;
struct Call {
    bool previous = inside;
    Call() { inside = true; }
    void Finish() { inside = previous; }
    ~Call() { Finish(); }
};
using LinuxOpenFn = jobject (*)(JNIEnv*, jobject, jstring, jint, jint);
using LinuxMkdirFn = void (*)(JNIEnv*, jobject, jstring, jint);
using LinuxRemoveFn = void (*)(JNIEnv*, jobject, jstring);
using LinuxRenameFn = void (*)(JNIEnv*, jobject, jstring, jstring);
using LinuxAccessFn = jboolean (*)(JNIEnv*, jobject, jstring, jint);
using LinuxStatFn = jobject (*)(JNIEnv*, jobject, jstring);
LinuxOpenFn orig_linux_open = nullptr;
LinuxMkdirFn orig_linux_mkdir = nullptr;
LinuxRemoveFn orig_linux_remove = nullptr;
LinuxRenameFn orig_linux_rename = nullptr;
LinuxAccessFn orig_linux_access = nullptr;
LinuxStatFn orig_linux_stat = nullptr;
LinuxStatFn orig_linux_lstat = nullptr;

bool StartsWithDir(const char* value, size_t value_len, const char* prefix, size_t prefix_len) {
    return value_len >= prefix_len &&
           memcmp(value, prefix, prefix_len) == 0 &&
           (value_len == prefix_len || value[prefix_len] == '/');
}

bool MaybeStoragePath(const char* value, size_t len) {
    return StartsWithDir(value, len, "/storage", 8) ||
           StartsWithDir(value, len, "/sdcard", 7);
}

bool ContainsDotDot(const char* value, size_t len) {
    for (size_t i = 0; i + 1 < len; ++i) {
        if (value[i] == '.' && value[i + 1] == '.') return true;
    }
    return false;
}

bool FormatProcFdLink(int dir, char* out, size_t out_size) {
    if (dir < 0 || out_size < 32) return false;
    static constexpr char kPrefix[] = "/proc/self/fd/";
    constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    memcpy(out, kPrefix, kPrefixLen);
    char digits[16];
    size_t count = 0;
    unsigned int value = static_cast<unsigned int>(dir);
    do {
        digits[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value != 0 && count < sizeof(digits));
    if (kPrefixLen + count + 1 > out_size) return false;
    for (size_t i = 0; i < count; ++i) {
        out[kPrefixLen + i] = digits[count - 1 - i];
    }
    out[kPrefixLen + count] = '\0';
    return true;
}

// Stack-only path resolution so hot non-storage I/O does zero heap allocations.
bool ResolveStoragePath(int dir, const char* path, char* out, size_t out_size, size_t* out_len) {
    if (!path || !*path || cached_public_root_len == 0 || out_size < 4096) return false;
    const size_t path_len = strnlen(path, 4096);
    if (path_len == 0 || path_len >= 4096) return false;

    char combined[4096];
    size_t combined_len = 0;
    if (path[0] == '/') {
        if (!MaybeStoragePath(path, path_len) && !ContainsDotDot(path, path_len)) return false;
        memcpy(combined, path, path_len + 1);
        combined_len = path_len;
    } else {
        char base[4096];
        long base_len = -1;
        if (dir == AT_FDCWD) {
            base_len = syscall(SYS_getcwd, base, sizeof(base));
            if (base_len <= 0) return false;
            base_len = static_cast<long>(strnlen(base, sizeof(base)));
        } else {
            char link[40];
            if (!FormatProcFdLink(dir, link, sizeof(link))) return false;
            base_len = syscall(SYS_readlinkat, AT_FDCWD, link, base, sizeof(base) - 1);
            if (base_len <= 0) return false;
            base[base_len] = '\0';
        }
        const size_t ubase_len = static_cast<size_t>(base_len);
        if (!MaybeStoragePath(base, ubase_len) && !ContainsDotDot(path, path_len)) return false;
        if (ubase_len + 1 + path_len >= sizeof(combined)) return false;
        memcpy(combined, base, ubase_len);
        combined[ubase_len] = '/';
        memcpy(combined + ubase_len + 1, path, path_len + 1);
        combined_len = ubase_len + 1 + path_len;
    }

    size_t seg_pos[256];
    size_t seg_len[256];
    size_t depth = 0;
    size_t pos = 0;
    while (pos < combined_len) {
        while (pos < combined_len && combined[pos] == '/') ++pos;
        if (pos >= combined_len) break;
        const size_t start = pos;
        while (pos < combined_len && combined[pos] != '/') ++pos;
        const size_t len = pos - start;
        if (len == 1 && combined[start] == '.') continue;
        if (len == 2 && combined[start] == '.' && combined[start + 1] == '.') {
            if (depth > 0) --depth;
            continue;
        }
        if (depth >= 256) return false;
        seg_pos[depth] = start;
        seg_len[depth] = len;
        ++depth;
    }

    size_t write_pos = 0;
    for (size_t i = 0; i < depth; ++i) {
        if (write_pos + 1 + seg_len[i] >= out_size) return false;
        out[write_pos++] = '/';
        memcpy(out + write_pos, combined + seg_pos[i], seg_len[i]);
        write_pos += seg_len[i];
    }
    out[write_pos] = '\0';

    for (const char* alias : {"/sdcard", "/storage/self/primary"}) {
        const size_t alias_len = strlen(alias);
        if (StartsWithDir(out, write_pos, alias, alias_len)) {
            const size_t rest_len = write_pos - alias_len;
            if (cached_public_root_len + rest_len >= out_size) return false;
            memmove(out + cached_public_root_len, out + alias_len, rest_len + 1);
            memcpy(out, cached_public_root, cached_public_root_len);
            write_pos = cached_public_root_len + rest_len;
            break;
        }
    }
    if (!StartsWithDir(out, write_pos, cached_public_root, cached_public_root_len)) return false;
    if (out_len != nullptr) *out_len = write_pos;
    return true;
}

void Emit(const char* operation, int dir, const char* path, int result, int error,
          bool directory = false, int target_dir = AT_FDCWD, const char* target = nullptr) {
    if (inside || queue_fd < 0 || (result < 0 && error == EFAULT)) {
        errno = error;
        return;
    }
    char source_buf[4096];
    size_t source_len = 0;
    if (!ResolveStoragePath(dir, path, source_buf, sizeof(source_buf), &source_len) ||
        source_len >= 1024) {
        errno = error;
        return;
    }
    char target_buf[4096];
    size_t target_len = 0;
    const bool has_target = target != nullptr &&
        ResolveStoragePath(target_dir, target, target_buf, sizeof(target_buf), &target_len) &&
        target_len < 1024;
    const char* rel = source_len > cached_public_root_len
        ? source_buf + cached_public_root_len + 1
        : "";
    const bool source_private = strncmp(rel, "Android/", 8) == 0 &&
        core::IsAppPrivateRelativePath(std::string(rel), app_policy.package_name());
    if (source_private) {
        if (!has_target) {
            errno = error;
            return;
        }
        const char* target_rel = target_len > cached_public_root_len
            ? target_buf + cached_public_root_len + 1
            : "";
        const bool target_private = strncmp(target_rel, "Android/", 8) == 0 &&
            core::IsAppPrivateRelativePath(std::string(target_rel), app_policy.package_name());
        if (target_private) {
            errno = error;
            return;
        }
    }
    inside = true;
    AppOperation packet;
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    packet.timestamp_ms = static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
    packet.starttime = process_start;
    packet.error = result < 0 ? error : 0;
    packet.flags = (result >= 0 ? 1 : 0) | (directory ? 4 : 0);
    const std::string relative(rel, source_len > cached_public_root_len
        ? source_len - cached_public_root_len - 1
        : 0);
    bool isolated = app_isolated;
    if (isolated && !relative.empty() && core::PolicyAllowsRelativePath(app_policy, relative)) {
        isolated = false;
    }
    if (isolated) {
        packet.flags |= 2;
        bool shared = false;
        for (const auto& folder : app_policy.shared_folders()) {
            if (relative == folder.target_dir() ||
                relative.rfind(folder.target_dir() + "/", 0) == 0) {
                shared = true;
            }
        }
        if (!shared && !cached_isolation_dir.empty()) {
            const std::string backing = cached_isolation_dir + "/" + relative;
            if (backing.size() < sizeof(packet.resolved)) {
                memcpy(packet.resolved, backing.data(), backing.size() + 1);
            }
        }
    }
    strncpy(packet.operation, operation, sizeof(packet.operation) - 1);
    memcpy(packet.path, source_buf, source_len + 1);
    if (has_target) {
        memcpy(packet.target, target_buf, target_len + 1);
    }
    if (flock(queue_fd, LOCK_EX | LOCK_NB) == 0) {
        struct stat st{};
        if (fstat(queue_fd, &st) == 0 && (st.st_mode & S_IWUSR) &&
            st.st_size <= static_cast<off_t>(sizeof(packet) * 511)) {
            const ssize_t ignored = syscall(SYS_write, queue_fd, &packet, sizeof(packet));
            (void)ignored;
        }
        flock(queue_fd, LOCK_UN);
    }
    inside = false;
    errno = error;
}

void EmitProvider(const char* operation, const char* uri, const char* target,
                   bool success, int error) {
    if (inside || queue_fd < 0 || operation == nullptr || uri == nullptr ||
        *uri == '\0' || strnlen(uri, 1024) >= 1024) {
        return;
    }
    inside = true;
    AppOperation packet;
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    packet.timestamp_ms = static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
    packet.starttime = process_start;
    packet.error = success ? 0 : error;
    packet.flags = success ? 1u : 0u;
    strncpy(packet.operation, operation, sizeof(packet.operation) - 1);
    strncpy(packet.path, uri, sizeof(packet.path) - 1);
    if (target != nullptr) strncpy(packet.target, target, sizeof(packet.target) - 1);
    if (flock(queue_fd, LOCK_EX | LOCK_NB) == 0) {
        struct stat st{};
        if (fstat(queue_fd, &st) == 0 && (st.st_mode & S_IWUSR) &&
            st.st_size <= static_cast<off_t>(sizeof(packet) * 511)) {
            const ssize_t ignored = syscall(SYS_write, queue_fd, &packet, sizeof(packet));
            (void)ignored;
        }
        flock(queue_fd, LOCK_UN);
    }
    inside = false;
}
void PublishPath(const char* path, bool is_dir) {
    if (!app_isolated || !has_published_dirs || path == nullptr || *path == '\0') return;
    char full_buf[4096];
    size_t full_len = 0;
    if (!ResolveStoragePath(AT_FDCWD, path, full_buf, sizeof(full_buf), &full_len) ||
        full_len <= cached_public_root_len + 1) {
        return;
    }
    const std::string relative(full_buf + cached_public_root_len + 1,
                               full_len - cached_public_root_len - 1);
    bool shared = false;
    for (const auto& published : app_policy.published_dirs()) {
        if (relative == published || relative.rfind(published + "/", 0) == 0) shared = true;
    }
    if (!shared) return;
    const int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (is_dir ? O_DIRECTORY : 0);
    const int fd = static_cast<int>(syscall(SYS_openat, AT_FDCWD, path, flags, 0));
    if (fd < 0) return;
    struct stat st{};
    if (fstat(fd, &st) == 0 && st.st_uid == getuid() &&
        (S_ISDIR(st.st_mode) || (S_ISREG(st.st_mode) && st.st_nlink == 1))) {
        if (fchmod(fd, S_ISDIR(st.st_mode) ? 0777 : (st.st_mode & 0111) | 0666) < 0) {
            __android_log_print(ANDROID_LOG_WARN, "YGShared", "cannot publish newly created entry");
        }
    }
    close(fd);
}

int ExtractExceptionErrno(JNIEnv* env, jthrowable exc) {
    if (exc != nullptr && errno_exception_class != nullptr && errno_field_id != nullptr &&
        env->IsInstanceOf(exc, errno_exception_class)) {
        const jint err = env->GetIntField(exc, errno_field_id);
        if (err > 0 && err <= 4095) return static_cast<int>(err);
    }
    return EACCES;
}

void EmitJniPath(JNIEnv* env, const char* operation, jstring jpath, bool succeeded, int err,
                 bool directory = false, jstring jtarget = nullptr) {
    if (inside || queue_fd < 0 || jpath == nullptr) return;
    const char* path = env->GetStringUTFChars(jpath, nullptr);
    if (path == nullptr) return;
    const char* target = jtarget != nullptr ? env->GetStringUTFChars(jtarget, nullptr) : nullptr;
    Emit(operation, AT_FDCWD, path, succeeded ? 0 : -1, succeeded ? 0 : err, directory, AT_FDCWD, target);
    if (target != nullptr) env->ReleaseStringUTFChars(jtarget, target);
    env->ReleaseStringUTFChars(jpath, path);
}

void EnsureParentDirs(const std::string& full_path) {
    if (full_path.size() <= cached_public_root_len + 1) return;
    size_t pos = cached_public_root_len + 1;
    while ((pos = full_path.find('/', pos)) != std::string::npos) {
        const std::string prefix = full_path.substr(0, pos);
        syscall(SYS_mkdirat, AT_FDCWD, prefix.c_str(), 0770);
        ++pos;
    }
}

bool ResolveHiddenRedirectCString(int dirfd, const char* raw, HiddenPathOp op,
                                  bool is_open_create, std::string* redirected_out) {
    if (!redirect_hidden_dirs || raw == nullptr || *raw == '\0' || redirected_out == nullptr) {
        return false;
    }
    char resolved[4096];
    size_t resolved_len = 0;
    if (!ResolveStoragePath(dirfd, raw, resolved, sizeof(resolved), &resolved_len)) {
        return false;
    }
    auto decision = EvaluateHiddenDirRedirect(
        app_policy,
        std::string_view(cached_public_root, cached_public_root_len),
        std::string_view(resolved, resolved_len),
        op);
    if (!decision.should_redirect) return false;
    if (decision.only_if_redirected_exists) {
        if (is_open_create) return false;
        struct stat st{};
        if (::lstat(decision.target_path.c_str(), &st) != 0) return false;
    }
    *redirected_out = std::move(decision.target_path);
    return true;
}

bool ResolveHiddenRedirectJString(JNIEnv* env, jstring jpath, HiddenPathOp op,
                                  bool is_open_create, std::string* redirected_out) {
    if (!redirect_hidden_dirs || jpath == nullptr || redirected_out == nullptr) return false;
    const char* raw = env->GetStringUTFChars(jpath, nullptr);
    if (raw == nullptr) return false;
    const bool ok = ResolveHiddenRedirectCString(AT_FDCWD, raw, op, is_open_create, redirected_out);
    env->ReleaseStringUTFChars(jpath, raw);
    return ok;
}

bool CopyFileAndUnlink(const std::string& src, const std::string& dst);

bool IsRedirectedDirectory(const std::string& path) {
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

int HookPltOpen(const char* path, int flags, ...) {
    mode_t mode = 0;
    if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list args;
        va_start(args, flags);
        mode = static_cast<mode_t>(va_arg(args, int));
        va_end(args);
    }
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::open(path, flags, mode);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral,
                                     (flags & O_CREAT) != 0, &redirected)) {
        if ((flags & O_CREAT) != 0) EnsureParentDirs(redirected);
        return ::open(redirected.c_str(), flags, mode);
    }
    return ::open(path, flags, mode);
}

int HookPltOpen2(const char* path, int flags) {
    return HookPltOpen(path, flags, 0);
}

int HookPltOpenAt(int dirfd, const char* path, int flags, ...) {
    mode_t mode = 0;
    if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list args;
        va_start(args, flags);
        mode = static_cast<mode_t>(va_arg(args, int));
        va_end(args);
    }
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::openat(dirfd, path, flags, mode);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(dirfd, path, HiddenPathOp::kGeneral,
                                     (flags & O_CREAT) != 0, &redirected)) {
        if ((flags & O_CREAT) != 0) EnsureParentDirs(redirected);
        return ::openat(AT_FDCWD, redirected.c_str(), flags, mode);
    }
    return ::openat(dirfd, path, flags, mode);
}

int HookPltOpenAt2(int dirfd, const char* path, int flags) {
    return HookPltOpenAt(dirfd, path, flags, 0);
}

int HookPltMkdir(const char* path, mode_t mode) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::mkdir(path, mode);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kMkdir, false, &redirected)) {
        EnsureParentDirs(redirected);
        return ::mkdir(redirected.c_str(), mode);
    }
    return ::mkdir(path, mode);
}

int HookPltMkdirAt(int dirfd, const char* path, mode_t mode) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::mkdirat(dirfd, path, mode);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(dirfd, path, HiddenPathOp::kMkdir, false, &redirected)) {
        EnsureParentDirs(redirected);
        return ::mkdirat(AT_FDCWD, redirected.c_str(), mode);
    }
    return ::mkdirat(dirfd, path, mode);
}

int HookPltUnlink(const char* path) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::unlink(path);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::unlink(redirected.c_str());
    }
    return ::unlink(path);
}

int HookPltUnlinkAt(int dirfd, const char* path, int flags) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::unlinkat(dirfd, path, flags);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(dirfd, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::unlinkat(AT_FDCWD, redirected.c_str(), flags);
    }
    return ::unlinkat(dirfd, path, flags);
}

int HookPltRmdir(const char* path) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::rmdir(path);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::rmdir(redirected.c_str());
    }
    return ::rmdir(path);
}

int HookPltRemove(const char* path) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::remove(path);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::remove(redirected.c_str());
    }
    return ::remove(path);
}

int HookPltRenameAtCommon(int olddirfd, const char* oldpath, int newdirfd, const char* newpath,
                          unsigned int flags, bool use_renameat2) {
    if (inside || !redirect_hidden_dirs || oldpath == nullptr || newpath == nullptr) {
        return use_renameat2
            ? static_cast<int>(syscall(SYS_renameat2, olddirfd, oldpath, newdirfd, newpath, flags))
            : ::renameat(olddirfd, oldpath, newdirfd, newpath);
    }
    Call call;
    std::string old_redirected;
    std::string new_redirected;
    const bool old_changed = ResolveHiddenRedirectCString(
        olddirfd, oldpath, HiddenPathOp::kGeneral, false, &old_redirected);
    const HiddenPathOp new_op =
        (old_changed && IsRedirectedDirectory(old_redirected))
            ? HiddenPathOp::kMkdir
            : HiddenPathOp::kGeneral;
    const bool new_changed = ResolveHiddenRedirectCString(
        newdirfd, newpath, new_op, false, &new_redirected);
    if (!old_changed && !new_changed) {
        return use_renameat2
            ? static_cast<int>(syscall(SYS_renameat2, olddirfd, oldpath, newdirfd, newpath, flags))
            : ::renameat(olddirfd, oldpath, newdirfd, newpath);
    }
    if (new_changed) EnsureParentDirs(new_redirected);
    const int eff_old_fd = old_changed ? AT_FDCWD : olddirfd;
    const char* eff_old = old_changed ? old_redirected.c_str() : oldpath;
    const int eff_new_fd = new_changed ? AT_FDCWD : newdirfd;
    const char* eff_new = new_changed ? new_redirected.c_str() : newpath;
    const int rc = use_renameat2
        ? static_cast<int>(syscall(SYS_renameat2, eff_old_fd, eff_old, eff_new_fd, eff_new, flags))
        : ::renameat(eff_old_fd, eff_old, eff_new_fd, eff_new);
    if (rc != 0 && errno == EXDEV && flags == 0 && (old_changed != new_changed)) {
        const int saved_errno = errno;
        char src_buf[4096];
        char dst_buf[4096];
        std::string src_str = old_changed ? old_redirected : std::string();
        std::string dst_str = new_changed ? new_redirected : std::string();
        if (src_str.empty() && ResolveStoragePath(olddirfd, oldpath, src_buf, sizeof(src_buf), nullptr)) {
            src_str = src_buf;
        }
        if (dst_str.empty() && ResolveStoragePath(newdirfd, newpath, dst_buf, sizeof(dst_buf), nullptr)) {
            dst_str = dst_buf;
        }
        if (!src_str.empty() && !dst_str.empty() && CopyFileAndUnlink(src_str, dst_str)) {
            return 0;
        }
        errno = saved_errno;
    }
    return rc;
}

int HookPltRename(const char* oldpath, const char* newpath) {
    return HookPltRenameAtCommon(AT_FDCWD, oldpath, AT_FDCWD, newpath, 0, false);
}

int HookPltRenameAt(int olddirfd, const char* oldpath, int newdirfd, const char* newpath) {
    return HookPltRenameAtCommon(olddirfd, oldpath, newdirfd, newpath, 0, false);
}

int HookPltRenameAt2(int olddirfd, const char* oldpath, int newdirfd, const char* newpath,
                     unsigned int flags) {
    return HookPltRenameAtCommon(olddirfd, oldpath, newdirfd, newpath, flags, true);
}

int HookPltStat(const char* path, struct stat* st) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::stat(path, st);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::stat(redirected.c_str(), st);
    }
    return ::stat(path, st);
}

int HookPltLstat(const char* path, struct stat* st) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::lstat(path, st);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::lstat(redirected.c_str(), st);
    }
    return ::lstat(path, st);
}

int HookPltFstatAt(int dirfd, const char* path, struct stat* st, int flags) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::fstatat(dirfd, path, st, flags);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(dirfd, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::fstatat(AT_FDCWD, redirected.c_str(), st, flags);
    }
    return ::fstatat(dirfd, path, st, flags);
}

int HookPltAccess(const char* path, int mode) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::access(path, mode);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::access(redirected.c_str(), mode);
    }
    return ::access(path, mode);
}

int HookPltFaccessAt(int dirfd, const char* path, int mode, int flags) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::faccessat(dirfd, path, mode, flags);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(dirfd, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::faccessat(AT_FDCWD, redirected.c_str(), mode, flags);
    }
    return ::faccessat(dirfd, path, mode, flags);
}

DIR* HookPltOpendir(const char* path) {
    if (inside || !redirect_hidden_dirs || path == nullptr) {
        return ::opendir(path);
    }
    Call call;
    std::string redirected;
    if (ResolveHiddenRedirectCString(AT_FDCWD, path, HiddenPathOp::kGeneral, false, &redirected)) {
        return ::opendir(redirected.c_str());
    }
    return ::opendir(path);
}

bool ShouldSkipPltLibrary(const char* path) {
    if (path == nullptr || path[0] != '/') return true;
    const char* base = strrchr(path, '/');
    base = base != nullptr ? base + 1 : path;
    if (strstr(base, ".so") == nullptr) return true;
    static constexpr const char* kSkipNames[] = {
        "libc.so", "libdl.so", "libm.so", "liblog.so", "libz.so",
        "libdl_android.so", "linker", "linker64",
    };
    for (const char* skip : kSkipNames) {
        if (strcmp(base, skip) == 0) return true;
    }
    return false;
}

int InstallHiddenRedirectPltHooks(zygisk::Api* api) {
    if (api == nullptr) return 0;
    dev_t self_dev = 0;
    ino_t self_ino = 0;
    Dl_info self_info{};
    if (dladdr(reinterpret_cast<void*>(&InstallHiddenRedirectPltHooks), &self_info) != 0 &&
        self_info.dli_fname != nullptr) {
        struct stat self_st{};
        if (::stat(self_info.dli_fname, &self_st) == 0) {
            self_dev = self_st.st_dev;
            self_ino = self_st.st_ino;
        }
    }

    FILE* fp = fopen("/proc/self/maps", "r");
    if (fp == nullptr) return 0;
    std::set<std::pair<dev_t, ino_t>> targets;
    char line[1024];
    while (fgets(line, sizeof(line), fp) != nullptr) {
        unsigned long start = 0;
        unsigned long end = 0;
        unsigned long offset = 0;
        unsigned int major_num = 0;
        unsigned int minor_num = 0;
        unsigned long long inode = 0;
        char perms[8]{};
        int path_offset = 0;
        if (sscanf(line, "%lx-%lx %7s %lx %x:%x %llu %n",
                   &start, &end, perms, &offset, &major_num, &minor_num, &inode,
                   &path_offset) < 7) {
            continue;
        }
        if (inode == 0 || path_offset <= 0) continue;
        const char* path = line + path_offset;
        while (*path == ' ' || *path == '\t') ++path;
        char clean_path[512];
        size_t len = strcspn(path, "\r\n");
        if (len == 0 || len >= sizeof(clean_path)) continue;
        memcpy(clean_path, path, len);
        clean_path[len] = '\0';
        if (ShouldSkipPltLibrary(clean_path)) continue;
        const dev_t dev = makedev(major_num, minor_num);
        const ino_t ino = static_cast<ino_t>(inode);
        if (self_ino != 0 && dev == self_dev && ino == self_ino) continue;
        targets.emplace(dev, ino);
    }
    fclose(fp);

    if (targets.empty()) return 0;
    struct PltEntry {
        const char* symbol;
        void* fn;
    };
    const PltEntry entries[] = {
        {"open", reinterpret_cast<void*>(HookPltOpen)},
        {"open64", reinterpret_cast<void*>(HookPltOpen)},
        {"__open_2", reinterpret_cast<void*>(HookPltOpen2)},
        {"openat", reinterpret_cast<void*>(HookPltOpenAt)},
        {"openat64", reinterpret_cast<void*>(HookPltOpenAt)},
        {"__openat_2", reinterpret_cast<void*>(HookPltOpenAt2)},
        {"mkdir", reinterpret_cast<void*>(HookPltMkdir)},
        {"mkdirat", reinterpret_cast<void*>(HookPltMkdirAt)},
        {"unlink", reinterpret_cast<void*>(HookPltUnlink)},
        {"unlinkat", reinterpret_cast<void*>(HookPltUnlinkAt)},
        {"rmdir", reinterpret_cast<void*>(HookPltRmdir)},
        {"remove", reinterpret_cast<void*>(HookPltRemove)},
        {"rename", reinterpret_cast<void*>(HookPltRename)},
        {"renameat", reinterpret_cast<void*>(HookPltRenameAt)},
        {"renameat2", reinterpret_cast<void*>(HookPltRenameAt2)},
        {"stat", reinterpret_cast<void*>(HookPltStat)},
        {"stat64", reinterpret_cast<void*>(HookPltStat)},
        {"lstat", reinterpret_cast<void*>(HookPltLstat)},
        {"lstat64", reinterpret_cast<void*>(HookPltLstat)},
        {"fstatat", reinterpret_cast<void*>(HookPltFstatAt)},
        {"fstatat64", reinterpret_cast<void*>(HookPltFstatAt)},
        {"access", reinterpret_cast<void*>(HookPltAccess)},
        {"faccessat", reinterpret_cast<void*>(HookPltFaccessAt)},
        {"opendir", reinterpret_cast<void*>(HookPltOpendir)},
    };
    static void* ignored_orig = nullptr;
    for (const auto& [dev, ino] : targets) {
        for (const auto& entry : entries) {
            api->pltHookRegister(dev, ino, entry.symbol, entry.fn, &ignored_orig);
        }
    }
    if (!api->pltHookCommit()) {
        __android_log_print(ANDROID_LOG_WARN, "YGMonitor",
                            "pid=%d pltHookCommit failed for %zu libraries",
                            getpid(), targets.size());
        return 0;
    }
    return static_cast<int>(targets.size());
}

bool CopyFileAndUnlink(const std::string& src, const std::string& dst) {
    struct stat st{};
    if (lstat(src.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    const int in_fd = open(src.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in_fd < 0) return false;
    EnsureParentDirs(dst);
    const int out_fd = open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
    if (out_fd < 0) {
        close(in_fd);
        return false;
    }
    char buffer[16384];
    bool ok = true;
    while (true) {
        const ssize_t n = read(in_fd, buffer, sizeof(buffer));
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        ssize_t written = 0;
        while (written < n) {
            const ssize_t w = write(out_fd, buffer + written, static_cast<size_t>(n - written));
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            written += w;
        }
        if (!ok) break;
    }
    close(in_fd);
    if (close(out_fd) != 0) ok = false;
    if (!ok) {
        unlink(dst.c_str());
        return false;
    }
    unlink(src.c_str());
    return true;
}

jobject HookLinuxOpen(JNIEnv* env, jobject thiz, jstring path, jint flags, jint mode) {
    Call call;
    std::string redirected;
    jstring effective_path = path;
    jstring owned_path = nullptr;
    if (ResolveHiddenRedirectJString(env, path, HiddenPathOp::kGeneral, (flags & O_CREAT) != 0,
                                     &redirected)) {
        if ((flags & O_CREAT) != 0) EnsureParentDirs(redirected);
        owned_path = env->NewStringUTF(redirected.c_str());
        if (owned_path != nullptr) effective_path = owned_path;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    jobject result = orig_linux_open(env, thiz, effective_path, flags, mode);
    jthrowable exc = env->ExceptionOccurred();
    int err = 0;
    bool succeeded = (exc == nullptr && result != nullptr);
    if (exc != nullptr) {
        env->ExceptionClear();
        err = ExtractExceptionErrno(env, exc);
    } else if (!succeeded) {
        err = EACCES;
    }
    if (succeeded && (flags & O_CREAT) && has_published_dirs && effective_path != nullptr) {
        const char* raw = env->GetStringUTFChars(effective_path, nullptr);
        if (raw != nullptr) {
            PublishPath(raw, false);
            env->ReleaseStringUTFChars(effective_path, raw);
        }
    }
    call.Finish();
    EmitJniPath(env, (flags & O_CREAT) ? "open(create)" : "open", effective_path, succeeded, err, false);
    if (owned_path != nullptr) env->DeleteLocalRef(owned_path);
    if (exc != nullptr) {
        env->Throw(exc);
        env->DeleteLocalRef(exc);
    }
    return result;
}

void HookLinuxMkdir(JNIEnv* env, jobject thiz, jstring path, jint mode) {
    Call call;
    std::string redirected;
    jstring effective_path = path;
    jstring owned_path = nullptr;
    if (ResolveHiddenRedirectJString(env, path, HiddenPathOp::kMkdir, false, &redirected)) {
        EnsureParentDirs(redirected);
        owned_path = env->NewStringUTF(redirected.c_str());
        if (owned_path != nullptr) effective_path = owned_path;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    orig_linux_mkdir(env, thiz, effective_path, mode);
    jthrowable exc = env->ExceptionOccurred();
    int err = 0;
    const bool succeeded = (exc == nullptr);
    if (exc != nullptr) {
        env->ExceptionClear();
        err = ExtractExceptionErrno(env, exc);
    }
    if (succeeded && has_published_dirs && effective_path != nullptr) {
        const char* raw = env->GetStringUTFChars(effective_path, nullptr);
        if (raw != nullptr) {
            PublishPath(raw, true);
            env->ReleaseStringUTFChars(effective_path, raw);
        }
    }
    call.Finish();
    EmitJniPath(env, "mkdir", effective_path, succeeded, err, true);
    if (owned_path != nullptr) env->DeleteLocalRef(owned_path);
    if (exc != nullptr) {
        env->Throw(exc);
        env->DeleteLocalRef(exc);
    }
}

void HookLinuxRemove(JNIEnv* env, jobject thiz, jstring path) {
    Call call;
    std::string redirected;
    jstring effective_path = path;
    jstring owned_path = nullptr;
    if (ResolveHiddenRedirectJString(env, path, HiddenPathOp::kGeneral, false, &redirected)) {
        owned_path = env->NewStringUTF(redirected.c_str());
        if (owned_path != nullptr) effective_path = owned_path;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    orig_linux_remove(env, thiz, effective_path);
    jthrowable exc = env->ExceptionOccurred();
    int err = 0;
    const bool succeeded = (exc == nullptr);
    if (exc != nullptr) {
        env->ExceptionClear();
        err = ExtractExceptionErrno(env, exc);
    }
    call.Finish();
    EmitJniPath(env, "unlink", effective_path, succeeded, err, false);
    if (owned_path != nullptr) env->DeleteLocalRef(owned_path);
    if (exc != nullptr) {
        env->Throw(exc);
        env->DeleteLocalRef(exc);
    }
}

void HookLinuxRename(JNIEnv* env, jobject thiz, jstring old_path, jstring new_path) {
    Call call;
    std::string old_redirected;
    std::string new_redirected;
    const bool old_changed = ResolveHiddenRedirectJString(
        env, old_path, HiddenPathOp::kGeneral, false, &old_redirected);
    const HiddenPathOp new_op =
        (old_changed && IsRedirectedDirectory(old_redirected))
            ? HiddenPathOp::kMkdir
            : HiddenPathOp::kGeneral;
    const bool new_changed = ResolveHiddenRedirectJString(
        env, new_path, new_op, false, &new_redirected);
    jstring effective_old = old_path;
    jstring effective_new = new_path;
    jstring owned_old = nullptr;
    jstring owned_new = nullptr;
    if (old_changed) {
        owned_old = env->NewStringUTF(old_redirected.c_str());
        if (owned_old != nullptr) effective_old = owned_old;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (new_changed) {
        EnsureParentDirs(new_redirected);
        owned_new = env->NewStringUTF(new_redirected.c_str());
        if (owned_new != nullptr) effective_new = owned_new;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    orig_linux_rename(env, thiz, effective_old, effective_new);
    jthrowable exc = env->ExceptionOccurred();
    int err = 0;
    bool succeeded = (exc == nullptr);
    if (exc != nullptr) {
        env->ExceptionClear();
        err = ExtractExceptionErrno(env, exc);
        if (err == EXDEV && (old_changed != new_changed)) {
            std::string src_str = old_redirected;
            std::string dst_str = new_redirected;
            if (!old_changed && old_path != nullptr) {
                const char* raw = env->GetStringUTFChars(old_path, nullptr);
                if (raw != nullptr) {
                    src_str = raw;
                    env->ReleaseStringUTFChars(old_path, raw);
                }
            }
            if (!new_changed && new_path != nullptr) {
                const char* raw = env->GetStringUTFChars(new_path, nullptr);
                if (raw != nullptr) {
                    dst_str = raw;
                    env->ReleaseStringUTFChars(new_path, raw);
                }
            }
            if (!src_str.empty() && !dst_str.empty() && CopyFileAndUnlink(src_str, dst_str)) {
                env->DeleteLocalRef(exc);
                exc = nullptr;
                err = 0;
                succeeded = true;
            }
        }
    }
    call.Finish();
    EmitJniPath(env, "rename", effective_old, succeeded, err, false, effective_new);
    if (owned_old != nullptr) env->DeleteLocalRef(owned_old);
    if (owned_new != nullptr) env->DeleteLocalRef(owned_new);
    if (exc != nullptr) {
        env->Throw(exc);
        env->DeleteLocalRef(exc);
    }
}

jboolean HookLinuxAccess(JNIEnv* env, jobject thiz, jstring path, jint mode) {
    Call call;
    std::string redirected;
    jstring effective_path = path;
    jstring owned_path = nullptr;
    if (ResolveHiddenRedirectJString(env, path, HiddenPathOp::kGeneral, false, &redirected)) {
        owned_path = env->NewStringUTF(redirected.c_str());
        if (owned_path != nullptr) effective_path = owned_path;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    const jboolean result = orig_linux_access(env, thiz, effective_path, mode);
    if (owned_path != nullptr) env->DeleteLocalRef(owned_path);
    return result;
}

jobject HookLinuxStat(JNIEnv* env, jobject thiz, jstring path) {
    Call call;
    std::string redirected;
    jstring effective_path = path;
    jstring owned_path = nullptr;
    if (ResolveHiddenRedirectJString(env, path, HiddenPathOp::kGeneral, false, &redirected)) {
        owned_path = env->NewStringUTF(redirected.c_str());
        if (owned_path != nullptr) effective_path = owned_path;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    jobject result = orig_linux_stat(env, thiz, effective_path);
    if (owned_path != nullptr) env->DeleteLocalRef(owned_path);
    return result;
}

jobject HookLinuxLstat(JNIEnv* env, jobject thiz, jstring path) {
    Call call;
    std::string redirected;
    jstring effective_path = path;
    jstring owned_path = nullptr;
    if (ResolveHiddenRedirectJString(env, path, HiddenPathOp::kGeneral, false, &redirected)) {
        owned_path = env->NewStringUTF(redirected.c_str());
        if (owned_path != nullptr) effective_path = owned_path;
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    jobject result = orig_linux_lstat(env, thiz, effective_path);
    if (owned_path != nullptr) env->DeleteLocalRef(owned_path);
    return result;
}
}  // namespace

bool InstallMonitorHooks(zygisk::Api* api, JNIEnv* env, const char* app_data, int uid,
                         uint64_t starttime, bool isolated,
                         const storage_isolation::v1::IsolationPolicy& policy, bool capture) {
    if (api == nullptr || env == nullptr) return false;
    app_uid = uid;
    process_start = starttime;
    app_isolated = isolated;
    app_policy = policy;
    has_published_dirs = app_policy.published_dirs_size() > 0;
    redirect_hidden_dirs = isolated && app_policy.redirect_hidden_dirs();
    const int formatted = snprintf(cached_public_root, sizeof(cached_public_root),
                                   "/storage/emulated/%d", app_uid / 100000);
    cached_public_root_len = formatted > 0 ? static_cast<size_t>(formatted) : 0;
    cached_isolation_dir = isolated
        ? core::IsolationDirFor("/data/adb/storage-isolation", app_policy)
        : std::string();
    if (capture && app_data != nullptr && *app_data != '\0') {
        const std::string cache = std::string(app_data) + "/cache";
        syscall(SYS_mkdirat, AT_FDCWD, cache.c_str(), 0700);
        const auto name = cache + "/yg-monitor-" + std::to_string(getpid()) + ".bin";
        syscall(SYS_unlinkat, AT_FDCWD, name.c_str(), 0); // Discard a dead process queue after PID reuse.
        queue_fd = static_cast<int>(syscall(
            SYS_openat, AT_FDCWD, name.c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600));
        struct stat st{};
        if (queue_fd < 0 || fstat(queue_fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid()) {
            if (queue_fd >= 0) close(queue_fd);
            queue_fd = -1;
        }
    }
    if (queue_fd < 0 && !redirect_hidden_dirs && !has_published_dirs) {
        return false;
    }
    if (errno_exception_class == nullptr) {
        jclass local = env->FindClass("android/system/ErrnoException");
        if (local != nullptr) {
            errno_exception_class = reinterpret_cast<jclass>(env->NewGlobalRef(local));
            errno_field_id = env->GetFieldID(local, "errno", "I");
            env->DeleteLocalRef(local);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    JNINativeMethod methods[] = {
        {const_cast<char*>("open"), const_cast<char*>("(Ljava/lang/String;II)Ljava/io/FileDescriptor;"),
         reinterpret_cast<void*>(HookLinuxOpen)},
        {const_cast<char*>("mkdir"), const_cast<char*>("(Ljava/lang/String;I)V"),
         reinterpret_cast<void*>(HookLinuxMkdir)},
        {const_cast<char*>("remove"), const_cast<char*>("(Ljava/lang/String;)V"),
         reinterpret_cast<void*>(HookLinuxRemove)},
        {const_cast<char*>("rename"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"),
         reinterpret_cast<void*>(HookLinuxRename)},
    };
    api->hookJniNativeMethods(env, "libcore/io/Linux", methods, 4);
    if (env->ExceptionCheck()) env->ExceptionClear();
    orig_linux_open = reinterpret_cast<LinuxOpenFn>(methods[0].fnPtr);
    orig_linux_mkdir = reinterpret_cast<LinuxMkdirFn>(methods[1].fnPtr);
    orig_linux_remove = reinterpret_cast<LinuxRemoveFn>(methods[2].fnPtr);
    orig_linux_rename = reinterpret_cast<LinuxRenameFn>(methods[3].fnPtr);
    int hooked = (orig_linux_open != nullptr ? 1 : 0) +
                 (orig_linux_mkdir != nullptr ? 1 : 0) +
                 (orig_linux_remove != nullptr ? 1 : 0) +
                 (orig_linux_rename != nullptr ? 1 : 0);
    int total = 4;
    int plt_libs = 0;
    if (redirect_hidden_dirs) {
        JNINativeMethod stat_methods[] = {
            {const_cast<char*>("access"), const_cast<char*>("(Ljava/lang/String;I)Z"),
             reinterpret_cast<void*>(HookLinuxAccess)},
            {const_cast<char*>("stat"), const_cast<char*>("(Ljava/lang/String;)Landroid/system/StructStat;"),
             reinterpret_cast<void*>(HookLinuxStat)},
            {const_cast<char*>("lstat"), const_cast<char*>("(Ljava/lang/String;)Landroid/system/StructStat;"),
             reinterpret_cast<void*>(HookLinuxLstat)},
        };
        api->hookJniNativeMethods(env, "libcore/io/Linux", stat_methods, 3);
        if (env->ExceptionCheck()) env->ExceptionClear();
        orig_linux_access = reinterpret_cast<LinuxAccessFn>(stat_methods[0].fnPtr);
        orig_linux_stat = reinterpret_cast<LinuxStatFn>(stat_methods[1].fnPtr);
        orig_linux_lstat = reinterpret_cast<LinuxStatFn>(stat_methods[2].fnPtr);
        hooked += (orig_linux_access != nullptr ? 1 : 0) +
                  (orig_linux_stat != nullptr ? 1 : 0) +
                  (orig_linux_lstat != nullptr ? 1 : 0);
        total += 3;
        plt_libs = InstallHiddenRedirectPltHooks(api);
    }
    __android_log_print(ANDROID_LOG_INFO, "YGMonitor",
                        "pid=%d mode=jni+plt hooked=%d/%d plt_libs=%d hidden_redirect=%d",
                        getpid(), hooked, total, plt_libs, redirect_hidden_dirs ? 1 : 0);
    return hooked > 0 || plt_libs > 0;
}

void RecordProviderOperation(const char* operation, const char* uri, const char* target,
                             bool success, int error) {
    EmitProvider(operation, uri, target, success, error);
}
}
