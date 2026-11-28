// SPDX-License-Identifier: Apache-2.0
#include "posix/mount_service.h"
#include "posix/isolation_stats.h"
#include "posix/mount_ops.h"
#include "core/policy.h"
#include <sched.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <fstream>

int main(int argc, char** argv) {
    if (argc != 2 || getuid() != 0) return 2;
    namespace pkg = yg::storage_isolation::v1;
    const std::string name = "YGMappingProbe-" + std::to_string(getpid());
    const std::string public_dir = "/storage/emulated/0/" + name;
    yg::posix::MountServiceConfig config;
    config.data_root = "/data/local/tmp/" + name;
    config.worker_path = argv[1];
    yg::posix::MountService service(config);
    std::string error;
    if (!service.EnsureLayout(error) || !yg::posix::Mkdirs(public_dir, 0777, error)) return 3;
    if (!yg::posix::Mkdirs(public_dir + "/Parent", 0777, error)) return 3;
    std::ofstream(public_dir + "/Parent/parent") << "parent";
    std::ofstream(public_dir + "/original") << "original";
    int ready[2];
    if (pipe(ready)) return 4;
    const pid_t child = fork();
    if (!child) {
        close(ready[0]);
        if (unshare(CLONE_NEWNS) || mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr)) _exit(5);
        const char signal = 'R';
        if (write(ready[1], &signal, 1) != 1) _exit(6);
        for (;;) pause();
    }
    close(ready[1]);
    char signal = 0;
    bool ok = child > 0 && read(ready[0], &signal, 1) == 1 && signal == 'R';
    close(ready[0]);
    pkg::ApplyIsolationRequest request;
    request.set_target_pid(child);
    auto* policy = request.mutable_policy();
    policy->set_package_name("com.yg.mappingprobe");
    auto* mapping = policy->add_path_mappings();
    mapping->set_request_path("Mapped/Nested");
    mapping->set_final_path(name);
    policy->add_whitelist_dirs("Mapped");
    auto* parent_mapping = policy->add_path_mappings();
    parent_mapping->set_request_path("Mapped"); parent_mapping->set_final_path(name + "/Parent");
    auto* automatic = policy->add_path_mappings();
    automatic->set_request_path("Auto"); automatic->set_final_path(name + "/AutoDestination");
    std::ofstream rules(config.data_root + "/zygisk.rules");
    rules << "10195 com.yg.mappingprobe Mapped\n#yg-policy " << yg::core::EncodeExtendedPolicy(*policy) << '\n';
    rules.close();
    chmod((config.data_root + "/zygisk.rules").c_str(), 0600);
    const std::string view = "/proc/" + std::to_string(child) + "/root/storage/emulated/0/";
    if (ok) {
        const auto result = service.Apply(request);
        ok = result.state() == pkg::TRANSACTION_COMMITTED;
        uint64_t count = 0;
        ok = ok && yg::posix::ReadIsolationCount(config.data_root, count) && count == 1;
        std::printf("apply=%d error=%s\n", ok, result.error().c_str());
    }
    if (ok) {
        std::ifstream input(view + "Mapped/Nested/original");
        std::string value;
        input >> value;
        ok = value == "original" && access((view + "Mapped/parent").c_str(), F_OK) == 0 && access((view + name).c_str(), F_OK) != 0;
        ok = ok && access((public_dir + "/AutoDestination").c_str(), F_OK) == 0;
        std::ofstream(view + "Mapped/Nested/written") << "mapped-write";
        std::ifstream written(public_dir + "/written");
        written >> value;
        ok = ok && value == "mapped-write";
        std::printf("mapped read/write and hidden original=%d\n", ok);
        pkg::RemoveIsolationRequest remove;
        remove.set_package_name(policy->package_name()); remove.set_target_pid(child);
        const auto result = service.Remove(remove);
        ok = ok && result.state() == pkg::TRANSACTION_ROLLED_BACK;
        ok = ok && access((view + name + "/original").c_str(), F_OK) == 0;
        ok = ok && access((view + "Mapped/Nested/original").c_str(), F_OK) != 0;
        std::string mountinfo;
        yg::posix::ReadSmallFile("/proc/" + std::to_string(child) + "/mountinfo", mountinfo, error);
        ok = ok && mountinfo.find(config.data_root + "/isolated/0/com.yg.mappingprobe/Mapped/Nested") == std::string::npos;
        std::printf("remove and mapping detach=%d error=%s\n", ok, result.error().c_str());
    }
    if (ok) {
        auto invalid = request;
        invalid.mutable_policy()->clear_path_mappings();
        auto* blocked = invalid.mutable_policy()->add_path_mappings();
        blocked->set_request_path("Blocked"); blocked->set_final_path(name + "/original/escape");
        const auto result = service.Apply(invalid);
        std::ifstream original(public_dir + "/original");
        std::string value;
        original >> value;
        ok = result.state() != pkg::TRANSACTION_COMMITTED && !result.error().empty() && value == "original";
        uint64_t count = 0;
        ok = ok && yg::posix::ReadIsolationCount(config.data_root, count) && count == 1;
        std::printf("reject file component without altering file=%d\n", ok);
    }
    if (child > 0) { kill(child, SIGKILL); waitpid(child, nullptr, 0); }
    rmdir((public_dir + "/AutoDestination").c_str());
    unlink((public_dir + "/Parent/parent").c_str()); rmdir((public_dir + "/Parent/Nested").c_str()); rmdir((public_dir + "/Parent").c_str());
    unlink((public_dir + "/original").c_str()); unlink((public_dir + "/written").c_str()); rmdir(public_dir.c_str());
    std::printf("%s (private fixture retained: %s)\n", ok ? "PASS" : "FAIL", config.data_root.c_str());
    return ok ? 0 : 1;
}
