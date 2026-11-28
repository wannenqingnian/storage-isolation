// SPDX-License-Identifier: Apache-2.0
#ifndef YG_ISOLATION_STATS_H
#define YG_ISOLATION_STATS_H
#include "posix/mount_ops.h"
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>

namespace yg { namespace posix {
struct IsolationStatsFd {
    explicit IsolationStatsFd(int value) : value(value) {}
    ~IsolationStatsFd() { if (value >= 0) close(value); }
    IsolationStatsFd(const IsolationStatsFd&) = delete;
    IsolationStatsFd& operator=(const IsolationStatsFd&) = delete;
    int value;
};
inline int OpenIsolationStatsDirectory(const std::string& root) {
    const int fd = OpenDirectorySafely(root);
    struct stat st{};
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_uid == 0 && !(st.st_mode & 0022)) return fd;
    if (fd >= 0) close(fd);
    return -1;
}
inline bool ReadIsolationCountAt(int dir, uint64_t& count) {
    count = 0;
    IsolationStatsFd file(openat(dir, "isolation-count", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (file.value < 0) return errno == ENOENT;
    struct stat st{};
    if (fstat(file.value, &st) || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 0022) || st.st_size < 2 || st.st_size > 20) return false;
    char text[21];
    size_t size = 0;
    while (size < sizeof(text)) {
        const ssize_t n = read(file.value, text + size, sizeof(text) - size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (!n) break;
        size += static_cast<size_t>(n);
    }
    if (size < 2 || size > 20 || text[size - 1] != '\n') return false;
    const auto parsed = std::from_chars(text, text + size - 1, count);
    return parsed.ec == std::errc{} && parsed.ptr == text + size - 1 && count <= INT64_MAX;
}
inline bool ReadIsolationCount(const std::string& root, uint64_t& count) {
    IsolationStatsFd dir(OpenIsolationStatsDirectory(root));
    return dir.value >= 0 && ReadIsolationCountAt(dir.value, count);
}
inline bool RecordSuccessfulIsolation(const std::string& root) {
    IsolationStatsFd dir(OpenIsolationStatsDirectory(root));
    if (dir.value < 0) return false;
    IsolationStatsFd lock(openat(dir.value, "isolation-count.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
    struct stat st{};
    if (lock.value < 0 || fstat(lock.value, &st) || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 0022) || st.st_nlink != 1) return false;
    while (flock(lock.value, LOCK_EX)) { if (errno != EINTR) return false; }
    uint64_t count = 0;
    if (!ReadIsolationCountAt(dir.value, count) || count == INT64_MAX) return false;
    // A separate lock survives rename, so daemon and Zygisk companions cannot lose increments.
    unlinkat(dir.value, "isolation-count.tmp", 0);
    IsolationStatsFd file(openat(dir.value, "isolation-count.tmp", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file.value < 0) return false;
    const std::string text = std::to_string(count + 1) + "\n";
    size_t offset = 0;
    while (offset < text.size()) {
        const ssize_t n = write(file.value, text.data() + offset, text.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        offset += static_cast<size_t>(n);
    }
    return fsync(file.value) == 0 && renameat(dir.value, "isolation-count.tmp", dir.value, "isolation-count") == 0 && fsync(dir.value) == 0;
}
} }
#endif
