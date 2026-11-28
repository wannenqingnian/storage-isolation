// SPDX-License-Identifier: Apache-2.0
#ifndef YG_POLICY_STORE_H
#define YG_POLICY_STORE_H
#include "core/policy.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
namespace yg { namespace posix {
inline bool LoadStoredRules(const std::string& root, std::vector<storage_isolation::v1::ManagerRule>& rules, std::string& error) {
    rules.clear();
    const int fd = open((root + "/zygisk.rules").c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) { if (errno == ENOENT) return true; error = "cannot read policies"; return false; }
    struct stat st{};
    std::string text;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 0022) && st.st_size <= 65536;
    char buffer[4096];
    while (ok) {
        const ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (n < 0) ok = false; break; }
        text.append(buffer, n);
        if (text.size() > 65536) ok = false;
    }
    close(fd);
    if (!ok) { error = "unsafe policy file"; return false; }
    return core::ParseStoredRules(text, rules, error);
}
inline storage_isolation::v1::IsolationPolicy StoredPolicy(const std::string& root, int user, const std::string& package) {
    std::vector<storage_isolation::v1::ManagerRule> rules;
    std::string error;
    if (LoadStoredRules(root, rules, error)) for (const auto& rule : rules) {
        if (rule.policy().user_id() == user && rule.policy().package_name() == package) return rule.policy();
    }
    storage_isolation::v1::IsolationPolicy policy;
    policy.set_user_id(user); policy.set_package_name(package);
    return policy;
}
} }
#endif
