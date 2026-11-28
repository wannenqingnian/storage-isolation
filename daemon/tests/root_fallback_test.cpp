// SPDX-License-Identifier: Apache-2.0
#include <filesystem>
#include <fstream>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <sched.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--target") {
        if (unshare(CLONE_NEWNS) || mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) ||
            setgid(10195) || setuid(10195) || prctl(PR_SET_DUMPABLE, 1)) return 2;
        const int ready = std::atoi(argv[2]);
        if (write(ready, "R", 1) != 1) return 2;
        close(ready);
        for (;;) pause();
    }
    if (argc != 3 || getuid() != 0) return 2;
    char pattern[] = "/data/local/tmp/yg-root-fallback-XXXXXX";
    char* created = mkdtemp(pattern);
    if (!created) return 2;
    const std::string root = created;
    std::ofstream(root + "/zygisk.rules") << "10195 com.yg.storageisolation.peer Download\n";
    chmod((root + "/zygisk.rules").c_str(), 0600);
    int ready[2]; if (pipe(ready)) return 2;
    const pid_t target = fork();
    if (!target) {
        close(ready[0]);
        execl(argv[0], "com.yg.storageisolation.peer", "--target", std::to_string(ready[1]).c_str(), nullptr);
        _exit(2);
    }
    close(ready[1]);
    char signal = 0;
    bool ok = target > 0 && read(ready[0], &signal, 1) == 1 && signal == 'R';
    close(ready[0]);
    const pid_t daemon = fork();
    if (!daemon) {
        const int log = open((root + "/daemon.log").c_str(), O_WRONLY | O_CREAT, 0600);
        dup2(log, STDERR_FILENO); close(log);
        execl(argv[1], argv[1], "--data-root", root.c_str(), "--socket", "yg_audit_root_fallback", "--worker-path", argv[2], nullptr);
        _exit(2);
    }
    bool covered = false;
    for (int i = 0; ok && daemon > 0 && i < 100; ++i) {
        usleep(100000);
        std::ifstream input("/proc/" + std::to_string(target) + "/mountinfo");
        const std::string mounts(std::istreambuf_iterator<char>(input), {});
        if (mounts.find(root.substr(5) + "/isolated/0/com.yg.storageisolation.peer") != std::string::npos) { covered = true; break; }
    }
    const bool installed = access("/data/adb/modules/yg_storage_isolation/module.prop", F_OK) == 0;
    std::printf("module_files_present=%d restore_mounts=false initial_isolation=%d\n", installed, covered);
    ok = ok && installed && covered;
    if (daemon > 0) { kill(daemon, SIGTERM); waitpid(daemon, nullptr, 0); }
    if (target > 0) { kill(target, SIGKILL); waitpid(target, nullptr, 0); }
    std::ifstream log(root + "/daemon.log"); std::string line;
    while (std::getline(log, line)) std::printf("%s\n", line.c_str());
    std::filesystem::remove_all(root);
    return ok ? 0 : 1;
}
