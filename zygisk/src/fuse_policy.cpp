// SPDX-License-Identifier: Apache-2.0
#include "fuse_policy.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "core/policy.h"

namespace yg {
namespace {
namespace pkg = storage_isolation::v1;

bool IsProviderPackage(const std::string& name) {
    return name == "com.google.android.providers.media.module" ||
           name == "com.android.providers.media.module" ||
           name == "com.android.providers.downloads" ||
           name == "android.process.media";
}

bool Within(const std::string& root, const std::string& path) {
    return !root.empty() &&
           (path == root ||
            (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
             path[root.size()] == '/'));
}

bool StripStorageRoot(const std::string& path, int32_t user_id, std::string* relative) {
    const auto user = std::to_string(user_id);
    const std::string roots[] = {
        "/storage/emulated/" + user,
        "/data/media/" + user,
        "/mnt/user/" + user + "/emulated/" + user,
        "/mnt/installer/" + user + "/emulated/" + user,
        "/mnt/androidwritable/" + user + "/emulated/" + user,
        "/mnt/pass_through/" + user + "/emulated/" + user,
        "/mnt/runtime/default/emulated/" + user,
        "/mnt/runtime/read/emulated/" + user,
        "/mnt/runtime/write/emulated/" + user,
    };
    for (const auto& root : roots) {
        if (path == root) {
            relative->clear();
            return true;
        }
        if (path.rfind(root + "/", 0) == 0) {
            *relative = path.substr(root.size() + 1);
            return true;
        }
    }
    return false;
}

bool SafeRelativePath(const std::string& path) {
    if (path.empty()) return true;
    if (path.front() == '/' || path.find('\0') != std::string::npos ||
        path.find('\\') != std::string::npos) {
        return false;
    }
    size_t start = 0;
    while (start <= path.size()) {
        const size_t end = path.find('/', start);
        const std::string part =
            path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part == "." || part == "..") return false;
        for (unsigned char c : part) {
            if (std::iscntrl(c) != 0) return false;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

bool PolicyEnabledForUid(const FuseRule& rule) {
    return rule.uid >= 10000 && rule.uid % 100000 >= 10000 &&
           rule.uid % 100000 < 20000 && !IsProviderPackage(rule.policy.package_name());
}

bool PolicyAllowsProviderTarget(const pkg::IsolationPolicy& policy,
                                const std::string& relative) {
    for (const auto& target : {policy.provider().media_target_dir(),
                               policy.provider().download_target_dir()}) {
        if (!target.empty() && Within(target, relative)) return true;
    }
    return false;
}

bool IsSqliteName(const std::string& name) {
    std::string lower;
    lower.reserve(name.size());
    for (unsigned char c : name) lower.push_back(static_cast<char>(std::tolower(c)));
    const char* suffixes[] = {
        ".db", ".db-wal", ".db-shm", ".sqlite", ".sqlite-wal",
        ".sqlite-shm", ".sqlite3", ".sqlite3-wal", ".sqlite3-shm",
    };
    for (const char* suffix : suffixes) {
        const size_t length = std::strlen(suffix);
        if (lower.size() > length &&
            lower.compare(lower.size() - length, length, suffix) == 0) {
            return true;
        }
    }
    return false;
}

bool MentionedByPackage(const std::string& relative, const std::string& package_name) {
    std::string lower = relative;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    size_t start = 0;
    while (start <= package_name.size()) {
        const size_t dot = package_name.find('.', start);
        const std::string token =
            package_name.substr(start, dot == std::string::npos ? std::string::npos
                                                                : dot - start);
        if (token.size() >= 4 &&
            std::any_of(token.begin(), token.end(),
                        [](unsigned char c) { return std::isalpha(c) != 0; })) {
            std::string lower_token = token;
            std::transform(lower_token.begin(), lower_token.end(), lower_token.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find(lower_token) != std::string::npos) return true;
        }
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return false;
}

}  // namespace

bool IsMediaProviderPackage(const std::string& package_name) {
    return package_name == "com.google.android.providers.media.module" ||
           package_name == "com.android.providers.media.module";
}

bool IsDefaultIgnorableCodePoint(uint32_t value) {
    return value == 0x00ad || value == 0x034f || value == 0x061c ||
           (value >= 0x115f && value <= 0x1160) ||
           (value >= 0x17b4 && value <= 0x17b5) ||
           (value >= 0x180b && value <= 0x180e) ||
           (value >= 0x200b && value <= 0x200f) ||
           (value >= 0x202a && value <= 0x202e) ||
           (value >= 0x2060 && value <= 0x206f) ||
           value == 0x3164 || (value >= 0xfe00 && value <= 0xfe0f) ||
           value == 0xfeff || value == 0xffa0 ||
           (value >= 0xfff0 && value <= 0xfff8) ||
           (value >= 0x1bca0 && value <= 0x1bca3) ||
           (value >= 0x1d173 && value <= 0x1d17a) ||
           (value >= 0xe0000 && value <= 0xe0fff);
}

bool HasDefaultIgnorable(const std::string& value) {
    if (std::none_of(value.begin(), value.end(),
                     [](unsigned char c) { return c >= 0xc2; })) {
        return false;
    }
    size_t index = 0;
    while (index < value.size()) {
        const auto first = static_cast<unsigned char>(value[index]);
        uint32_t point = 0;
        size_t length = 0;
        if (first < 0x80) {
            point = first;
            length = 1;
        } else if ((first & 0xe0) == 0xc0) {
            point = first & 0x1f;
            length = 2;
        } else if ((first & 0xf0) == 0xe0) {
            point = first & 0x0f;
            length = 3;
        } else if ((first & 0xf8) == 0xf0) {
            point = first & 0x07;
            length = 4;
        } else {
            return false;
        }
        if (index + length > value.size()) return false;
        bool valid = true;
        for (size_t offset = 1; offset < length; ++offset) {
            const auto next = static_cast<unsigned char>(value[index + offset]);
            if ((next & 0xc0) != 0x80) {
                valid = false;
                break;
            }
            point = (point << 6) | (next & 0x3f);
        }
        if (!valid) return false;
        if (IsDefaultIgnorableCodePoint(point)) return true;
        index += length;
    }
    return false;
}

std::string RemoveDefaultIgnorable(const std::string& value) {
    std::string result;
    result.reserve(value.size());
    size_t index = 0;
    while (index < value.size()) {
        const auto first = static_cast<unsigned char>(value[index]);
        size_t length = 1;
        uint32_t point = first;
        bool valid = true;
        if (first < 0x80) {
            length = 1;
        } else if ((first & 0xe0) == 0xc0) {
            point = first & 0x1f;
            length = 2;
        } else if ((first & 0xf0) == 0xe0) {
            point = first & 0x0f;
            length = 3;
        } else if ((first & 0xf8) == 0xf0) {
            point = first & 0x07;
            length = 4;
        } else {
            valid = false;
        }
        if (valid && index + length > value.size()) valid = false;
        for (size_t offset = 1; valid && offset < length; ++offset) {
            const auto next = static_cast<unsigned char>(value[index + offset]);
            if ((next & 0xc0) != 0x80) {
                valid = false;
                break;
            }
            point = (point << 6) | (next & 0x3f);
        }
        if (valid && IsDefaultIgnorableCodePoint(point)) {
            index += length;
            continue;
        }
        result.push_back(value[index]);
        ++index;
    }
    return result;
}

bool NormalizeFuseStoragePath(const std::string& path, int32_t user_id,
                              std::string* relative) {
    if (relative == nullptr || user_id < 0 || path.empty() ||
        path.find('\0') != std::string::npos) {
        return false;
    }
    relative->clear();
    if (path.front() == '/') {
        if (!StripStorageRoot(path, user_id, relative)) return false;
    } else {
        *relative = path;
    }
    return SafeRelativePath(*relative);
}

bool FuseStorageAccessAllowed(const FusePolicySet& rules, int32_t caller_uid,
                              const std::string& path, std::string* reason,
                              const std::string& caller_package) {
    if (reason != nullptr) reason->clear();
    if (caller_uid < 10000 || caller_uid % 100000 < 10000 ||
        caller_uid % 100000 >= 20000) {
        if (reason != nullptr) *reason = "caller is not an ordinary app";
        return false;
    }
    const int32_t user_id = caller_uid / 100000;
    std::string relative;
    if (!NormalizeFuseStoragePath(path, user_id, &relative)) {
        if (reason != nullptr) *reason = "unsafe or unrelated storage path";
        return false;
    }
    for (const auto& rule : rules) {
        if (rule.uid != caller_uid || !PolicyEnabledForUid(rule) ||
            rule.policy.user_id() != user_id ||
            (!caller_package.empty() &&
             rule.policy.package_name() != caller_package)) {
            continue;
        }
        if (core::PolicyAllowsRelativePath(rule.policy, relative) ||
            PolicyAllowsProviderTarget(rule.policy, relative)) {
            return true;
        }
    }
    if (reason != nullptr) *reason = "path is outside every enabled policy";
    return false;
}

bool IsPrivateOwnerSqlitePath(const std::string& path, int32_t user_id,
                              std::string* owner_package,
                              std::string* relative) {
    if (owner_package != nullptr) owner_package->clear();
    if (relative != nullptr) relative->clear();
    std::string value;
    if (!NormalizeFuseStoragePath(path, user_id, &value) ||
        value.rfind("Android/media/", 0) != 0) {
        return false;
    }
    const auto start = std::strlen("Android/media/");
    const auto slash = value.find('/', start);
    if (slash == std::string::npos || slash == start) return false;
    const std::string owner = value.substr(start, slash - start);
    if (!core::ValidatePackageName(owner).empty() || IsProviderPackage(owner)) return false;
    const std::string file = value.substr(value.rfind('/') + 1);
    if (file.empty() || !IsSqliteName(file)) {
        return false;
    }
    if (owner_package != nullptr) *owner_package = owner;
    if (relative != nullptr) *relative = value;
    return true;
}

bool PrivateOwnerSqliteAccessAllowed(const FusePolicySet& rules, int32_t caller_uid,
                                     const std::string& path,
                                     const std::string& caller_package) {
    const int32_t user_id = caller_uid / 100000;
    std::string owner;
    std::string relative;
    if (!IsPrivateOwnerSqlitePath(path, user_id, &owner, &relative)) return false;
    const FuseRule* owner_rule = nullptr;
    for (const auto& rule : rules) {
        if (rule.uid / 100000 == user_id && PolicyEnabledForUid(rule) &&
            rule.policy.package_name() == owner) {
            owner_rule = &rule;
            break;
        }
    }
    if (owner_rule == nullptr) return false;
    if (caller_uid == owner_rule->uid &&
        (caller_package.empty() || caller_package == owner)) {
        return true;
    }
    for (const auto& rule : rules) {
        if (rule.uid == caller_uid && PolicyEnabledForUid(rule) &&
            (caller_package.empty() ||
             rule.policy.package_name() == caller_package) &&
            MentionedByPackage(relative, rule.policy.package_name())) {
            return true;
        }
    }
    return false;
}

bool FuseNeedsUserspace(const FusePolicySet& rules, int32_t caller_uid,
                        const std::string& path,
                        const std::string& caller_package) {
    return PrivateOwnerSqliteAccessAllowed(rules, caller_uid, path,
                                           caller_package);
}

}  // namespace yg
