// SPDX-License-Identifier: Apache-2.0
#include "posix/isolation_stats.h"
#include <sys/wait.h>
#include <cstdio>
#include <fstream>

int main() {
    if (getuid() != 0) return 2;
    const std::string root = "/data/local/tmp/yg-stats-" + std::to_string(getpid());
    if (mkdir(root.c_str(), 0700)) return 2;
    int checks = 0, failures = 0;
    auto check = [&](bool ok) { ++checks; if (!ok) { ++failures; std::printf("failed check %d\n", checks); } };
    uint64_t count = 999;
    check(yg::posix::ReadIsolationCount(root, count) && count == 0);
    check(yg::posix::RecordSuccessfulIsolation(root));
    check(yg::posix::ReadIsolationCount(root, count) && count == 1);
    pid_t children[4]{};
    for (auto& child : children) {
        child = fork();
        if (!child) {
            for (int i = 0; i < 25; ++i) if (!yg::posix::RecordSuccessfulIsolation(root)) _exit(1);
            _exit(0);
        }
    }
    for (const auto child : children) {
        int status = 0;
        check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    check(yg::posix::ReadIsolationCount(root, count) && count == 101);
    struct stat st{};
    check(stat((root + "/isolation-count").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    const std::string file = root + "/isolation-count";
    for (const std::string text : {"", "1x\n", "-1\n", "2\n3\n", "9223372036854775808\n"}) {
        std::ofstream(file) << text;
        check(!yg::posix::ReadIsolationCount(root, count));
        check(!yg::posix::RecordSuccessfulIsolation(root));
    }
    std::ofstream(file) << "9223372036854775807\n";
    check(yg::posix::ReadIsolationCount(root, count) && count == INT64_MAX);
    check(!yg::posix::RecordSuccessfulIsolation(root));
    unlink(file.c_str());
    const std::string other = root + "/other";
    std::ofstream(other) << "7\n";
    check(symlink(other.c_str(), file.c_str()) == 0);
    check(!yg::posix::ReadIsolationCount(root, count) && !yg::posix::RecordSuccessfulIsolation(root));
    std::string text;
    std::ifstream(other) >> text;
    check(text == "7");
    unlink(file.c_str()); unlink(other.c_str());
    std::ofstream(file) << "8\n";
    chmod(file.c_str(), 0666);
    check(!yg::posix::ReadIsolationCount(root, count) && !yg::posix::RecordSuccessfulIsolation(root));
    unlink(file.c_str()); unlink((root + "/isolation-count.lock").c_str());
    unlink((root + "/isolation-count.tmp").c_str()); rmdir(root.c_str());
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
