// SPDX-License-Identifier: Apache-2.0
#include "core/policy.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <iomanip>
#include "core/export_rules.h"

namespace yg {
namespace core {

namespace pkg = yg::storage_isolation::v1;

namespace {

bool Within(const std::string& root, const std::string& path) {
    return !root.empty() && (path == root ||
        (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
         path[root.size()] == '/'));
}

bool MatchComponent(const std::string& pattern, const std::string& value) {
    size_t pattern_pos = 0;
    size_t value_pos = 0;
    size_t star = std::string::npos;
    size_t retry = 0;
    while (value_pos < value.size()) {
        if (pattern_pos < pattern.size() &&
            (pattern[pattern_pos] == '?' || pattern[pattern_pos] == value[value_pos])) {
            ++pattern_pos;
            ++value_pos;
        } else if (pattern_pos < pattern.size() && pattern[pattern_pos] == '*') {
            star = pattern_pos++;
            retry = value_pos;
        } else if (star != std::string::npos) {
            pattern_pos = star + 1;
            value_pos = ++retry;
        } else {
            return false;
        }
    }
    while (pattern_pos < pattern.size() && pattern[pattern_pos] == '*') ++pattern_pos;
    return pattern_pos == pattern.size();
}

std::string StripRulePrefix(const std::string& rule) {
    return !rule.empty() && rule.front() == '!' ? rule.substr(1) : rule;
}

bool RuleMatches(const std::string& rule, const std::string& path) {
    size_t rule_start = 0;
    size_t path_start = 0;
    while (rule_start <= rule.size() && path_start <= path.size()) {
        const size_t rule_end = rule.find('/', rule_start);
        const size_t path_end = path.find('/', path_start);
        const std::string rule_part = rule.substr(
            rule_start, rule_end == std::string::npos ? std::string::npos : rule_end - rule_start);
        const std::string path_part = path.substr(
            path_start, path_end == std::string::npos ? std::string::npos : path_end - path_start);
        if (!MatchComponent(rule_part, path_part)) return false;
        if (rule_end == std::string::npos || path_end == std::string::npos) {
            return rule_end == std::string::npos && path_end == std::string::npos;
        }
        rule_start = rule_end + 1;
        path_start = path_end + 1;
    }
    return rule.empty() && path.empty();
}

std::vector<std::string> SplitPath(const std::string& path) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        parts.push_back(path.substr(
            start, slash == std::string::npos ? std::string::npos : slash - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return parts;
}

bool RulePrefixMatches(const std::string& rule, const std::string& path) {
    const auto rule_parts = SplitPath(rule);
    const auto path_parts = SplitPath(path);
    if (rule_parts.size() > path_parts.size()) return false;
    for (size_t i = 0; i < rule_parts.size(); ++i) {
        if (!MatchComponent(rule_parts[i], path_parts[i])) return false;
    }
    return true;
}

bool RuleCovers(const std::string& rule, const std::string& path) {
    return RulePrefixMatches(rule, path);
}

bool RuleNavigation(const std::string& rule, const std::string& path) {
    if (path.empty()) return true;
    const auto rule_parts = SplitPath(rule);
    const auto path_parts = SplitPath(path);
    const size_t shared = std::min(rule_parts.size(), path_parts.size());
    for (size_t i = 0; i < shared; ++i) {
        if (!MatchComponent(rule_parts[i], path_parts[i])) return false;
    }
    return true;
}

bool MatchesRule(const std::string& rule, const std::string& relative_path,
                 bool navigation) {
    const std::string pattern = StripRulePrefix(rule);
    if (PathPatternMatches(pattern, relative_path)) return true;
    if (navigation) return RuleNavigation(pattern, relative_path);
    return RuleCovers(pattern, relative_path);
}

bool AllowsFromRules(const google::protobuf::RepeatedPtrField<std::string>& rules,
                     const std::string& relative_path, bool navigation) {
    bool allowed = false;
    for (const auto& rule : rules) {
        if (rule.empty() || rule.front() == '!') continue;
        if (MatchesRule(rule, relative_path, navigation)) allowed = true;
    }
    return allowed;
}

bool BlockedByExclusion(const pkg::IsolationPolicy& policy,
                        const std::string& relative_path, bool /*navigation*/) {
    for (const auto& rule : policy.whitelist_dirs()) {
        if (rule.size() < 2 || rule.front() != '!') continue;
        if (PathPatternMatches(rule, relative_path) ||
            RuleCovers(StripRulePrefix(rule), relative_path)) {
            return true;
        }
    }
    return false;
}

bool MappedRelativePath(const pkg::IsolationPolicy& policy,
                        const std::string& relative_path, bool navigation) {
    for (const auto& mapping : policy.path_mappings()) {
        if (Within(mapping.request_path(), relative_path)) return true;
        if (navigation && (relative_path.empty() ||
            Within(relative_path, mapping.request_path()))) return true;
    }
    return false;
}

}  // namespace

bool IsSafeProviderTarget(const std::string& target) {
    if (target.empty()) return true;
    if (target.size() >= 4096 || target.find('\0') != std::string::npos) return false;

    std::string decoded;
    decoded.reserve(target.size());
    for (size_t i = 0; i < target.size(); ++i) {
        if (target[i] != '%' || i + 2 >= target.size()) {
            decoded.push_back(target[i]);
            continue;
        }
        const auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        };
        const int high = hex(target[i + 1]);
        const int low = hex(target[i + 2]);
        if (high < 0 || low < 0) {
            decoded.push_back(target[i]);
            continue;
        }
        const char value = static_cast<char>((high << 4) | low);
        if (value == '\0' || value == '/' || value == '\\') return false;
        decoded.push_back(value);
        i += 2;
    }

    size_t start = 0;
    while (start <= decoded.size()) {
        const size_t end = decoded.find_first_of("/?#", start);
        const std::string component = decoded.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (component == "." || component == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

std::string ValidateWhitelistDir(const std::string& dir) {
    if (dir.empty() || dir.size() >= 4096) {
        return "empty directory name";
    }
    if (dir[0] == '/' || dir[0] == '\\') {
        return "directory must be relative: " + dir;
    }
    if (dir.find('\0') != std::string::npos) {
        return "directory contains NUL";
    }

    // Split on '/' and check every component.
    size_t start = 0;
    while (start <= dir.size()) {
        const size_t slash = dir.find('/', start);
        const std::string component =
            dir.substr(start, slash == std::string::npos ? std::string::npos
                                                         : slash - start);
        if (component.empty() || component.size() > 255 || component.find('\\') != std::string::npos) {
            return "empty path component in " + dir;
        }
        if (component == "." || component == "..") {
            return "dot component in " + dir;
        }
        for (char c : component) {
            if (std::iscntrl(static_cast<unsigned char>(c)) != 0) {
                return "control character in " + dir;
            }
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }

    if (dir.rfind(".yg-", 0) == 0) {
        return "reserved prefix: " + dir;
    }
    return std::string();
}

bool HasPathWildcard(const std::string& path) {
    return path.find('*') != std::string::npos || path.find('?') != std::string::npos;
}

bool PathPatternMatches(const std::string& pattern, const std::string& path) {
    return RuleMatches(StripRulePrefix(pattern), path);
}

bool PolicyAllowsRelativePath(const pkg::IsolationPolicy& policy, const std::string& relative_path,
                              bool navigation) {
    // Explicit mappings are the highest-priority readability rule.
    if (MappedRelativePath(policy, relative_path, navigation)) return true;
    if (BlockedByExclusion(policy, relative_path, navigation)) return false;
    if (AllowsFromRules(policy.whitelist_dirs(), relative_path, navigation)) return true;
    return AllowsFromRules(policy.readonly_dirs(), relative_path, navigation);
}

bool PolicyPathIsReadOnly(const pkg::IsolationPolicy& policy, const std::string& path) {
    return AllowsFromRules(policy.readonly_dirs(), path, false);
}

bool PolicyAllowsWritableRelativePath(const pkg::IsolationPolicy& policy,
                                      const std::string& relative_path) {
    if (PolicyPathIsReadOnly(policy, relative_path)) return false;
    if (MappedRelativePath(policy, relative_path, false)) return true;
    if (BlockedByExclusion(policy, relative_path, false)) return false;
    return AllowsFromRules(policy.whitelist_dirs(), relative_path, false);
}

std::string ValidatePackageName(const std::string& package_name) {
    if (package_name.empty()) {
        return "empty package name";
    }
    if (package_name.size() > 256) {
        return "package name too long";
    }

    size_t start = 0;
    while (start <= package_name.size()) {
        const size_t dot = package_name.find('.', start);
        const std::string component =
            package_name.substr(start, dot == std::string::npos
                                           ? std::string::npos
                                           : dot - start);
        if (component.empty()) {
            return "empty component in package name: " + package_name;
        }
        if (!std::isalpha(static_cast<unsigned char>(component[0])) &&
            component[0] != '_') {
            return "component does not start with a letter: " + package_name;
        }
        for (char c : component) {
            if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '_') {
                return "invalid character in package name: " + package_name;
            }
        }
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    return std::string();
}

std::string ValidatePolicy(const pkg::IsolationPolicy& policy) {
    const std::string package_error = ValidatePackageName(policy.package_name());
    if (!package_error.empty()) {
        return package_error;
    }
    if (policy.user_id() < 0) {
        return "negative user id";
    }
    if (policy.user_id() > 21474 || !pkg::StorageLocation_IsValid(policy.storage_location())) return "invalid storage location or user";
    if (policy.whitelist_dirs_size() > 128 || policy.direct_whitelist_dirs_size() > 128 ||
        policy.readonly_dirs_size() > 128 ||
        policy.shared_folders_size() > 32 || policy.template_ids_size() > 32 ||
        policy.path_mappings_size() > 64) return "too many accessible directories";
    for (const auto& dir : policy.direct_whitelist_dirs()) {
        if (!ValidateWhitelistDir(StripRulePrefix(dir)).empty()) {
            return "invalid direct whitelist directory";
        }
    }
    std::set<std::string> template_ids;
    for (const auto& id : policy.template_ids()) {
        if (id.empty() || id.size() > 64 || !template_ids.insert(id).second) return "invalid or duplicate template ID";
        for (unsigned char c : id) if (!std::isalnum(c) && c != '-' && c != '_') return "invalid template ID";
    }
    for (const std::string& dir : policy.whitelist_dirs()) {
        const std::string error = ValidateWhitelistDir(StripRulePrefix(dir));
        if (!error.empty()) {
            return error;
        }
    }
    bool whitelist_allows_something = false;
    std::set<std::string> whitelist_rules;
    for (const std::string& rule : policy.whitelist_dirs()) {
        if (rule.empty() || !whitelist_rules.insert(rule).second) return "duplicate whitelist rule";
        if (rule.front() == '!' && rule.size() == 1) return "empty exclusion rule";
        if (rule.front() != '!') whitelist_allows_something = true;
    }
    if (!policy.whitelist_dirs().empty() && !whitelist_allows_something) return "whitelist contains only exclusions";
    std::set<std::string> readonly_rules;
    for (const auto& rule : policy.readonly_dirs()) {
        if (rule.empty() || rule.front() == '!') return "invalid readonly exclusion";
        if (!ValidateWhitelistDir(rule).empty()) return "invalid readonly directory";
        if (!readonly_rules.insert(rule).second) return "duplicate readonly rule";
    }
    for (const auto& share : policy.shared_folders()) {
        if (!ValidatePackageName(share.owner_package()).empty() || share.owner_package() == policy.package_name() ||
            !ValidateWhitelistDir(share.source_dir()).empty() || !ValidateWhitelistDir(share.target_dir()).empty()) return "invalid shared folder";
        for (const auto& rule : policy.whitelist_dirs()) {
            if (rule.empty() || rule.front() == '!') continue;
            if (RuleCovers(StripRulePrefix(rule), share.target_dir()) ||
                ExportPathsOverlap(StripRulePrefix(rule), share.target_dir())) {
                return "shared and accessible directories overlap";
            }
        }
        for (const auto& rule : policy.readonly_dirs()) {
            if (RuleCovers(rule, share.target_dir()) || ExportPathsOverlap(rule, share.target_dir())) {
                return "shared and readonly directories overlap";
            }
        }
        for (const auto& other : policy.shared_folders()) {
            if (&other == &share) continue;
            if (ExportPathsOverlap(other.target_dir(), share.target_dir())) return "shared directories overlap";
        }
    }
    for (const auto& target : {policy.provider().media_target_dir(), policy.provider().download_target_dir()}) {
        if (!target.empty() && !ValidateWhitelistDir(target).empty()) return "invalid provider target directory";
    }
    std::set<std::string> mapping_requests;
    for (const auto& mapping : policy.path_mappings()) {
        if (!ValidateWhitelistDir(mapping.request_path()).empty() ||
            !ValidateWhitelistDir(mapping.final_path()).empty() ||
            mapping.request_path() == mapping.final_path()) return "invalid path mapping";
        if (!mapping_requests.insert(mapping.request_path()).second) return "duplicate mapping request";
        for (const auto& share : policy.shared_folders()) {
            if (ExportPathsOverlap(share.target_dir(), mapping.request_path()) ||
                RuleCovers(share.target_dir(), mapping.request_path())) {
                return "mapping request overlaps a shared folder";
            }
        }
    }
    if (policy.published_dirs_size() > 256) return "too many published directories";
    for (const auto& dir : policy.published_dirs()) if (!ValidateWhitelistDir(dir).empty()) return "invalid published directory";
    return std::string();
}

std::string IsolationDirFor(const std::string& data_root,
                            const pkg::IsolationPolicy& policy) {
    const auto user = std::to_string(policy.user_id());
    const auto& name = policy.package_name();
    if (policy.storage_location() == pkg::STORAGE_LOCATION_APP_DATA) return "/data/user/" + user + "/" + name + "/files/yg-isolated";
    if (policy.storage_location() == pkg::STORAGE_LOCATION_APP_CACHE) return "/data/user/" + user + "/" + name + "/cache/yg-isolated";
    if (policy.storage_location() == pkg::STORAGE_LOCATION_EXTERNAL_DATA) return "/data/media/" + user + "/Android/data/" + name + "/files/yg-isolated";
    std::string path = data_root;
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    path += "isolated/";
    path += std::to_string(policy.user_id());
    path.push_back('/');
    path += policy.package_name();
    return path;
}

std::string EncodeExtendedPolicy(const pkg::IsolationPolicy& policy) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : policy.SerializeAsString()) { out += digits[c >> 4]; out += digits[c & 15]; }
    return out;
}

bool DecodeExtendedPolicy(const std::string& hex, pkg::IsolationPolicy& policy,
                          std::string* error) {
    if (error) error->clear();
    if (hex.size() > 65536 || hex.size() % 2) {
        if (error) *error = "invalid hexadecimal length";
        return false;
    }
    const auto digit = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    std::string bytes;
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int a = digit(hex[i]), b = digit(hex[i + 1]);
        if (a < 0 || b < 0) {
            if (error) *error = "invalid hexadecimal digit";
            return false;
        }
        bytes += static_cast<char>((a << 4) | b);
    }
    if (!policy.ParseFromString(bytes)) {
        if (error) *error = "invalid protobuf payload";
        return false;
    }
    const std::string validation_error = ValidatePolicy(policy);
    if (!validation_error.empty()) {
        if (error) *error = validation_error;
        return false;
    }
    return true;
}

bool ParseStoredRules(const std::string& text, std::vector<pkg::ManagerRule>& rules, std::string& error) {
    rules.clear();
    if (text.size() > 65536) { error = "rules exceed 64 KiB"; return false; }
    std::istringstream lines(text);
    std::set<std::pair<int, std::string>> seen;
    std::string line;
    bool can_extend = false;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("#yg-disabled ", 0) == 0) {
            std::istringstream fields(line.substr(13));
            int uid = -1;
            std::string hex, extra;
            std::string decode_error;
            pkg::ManagerRule rule;
            if (!(fields >> uid >> hex) || (fields >> extra) || uid < 0 || uid % 100000 < 10000 || uid % 100000 >= 20000 ||
                !DecodeExtendedPolicy(hex, *rule.mutable_policy(), &decode_error) || rule.policy().user_id() != uid / 100000 ||
                !seen.emplace(uid, rule.policy().package_name()).second || rules.size() >= 256) {
                error = decode_error.empty() ? "invalid disabled policy" : "invalid disabled policy: " + decode_error;
                return false;
            }
            rule.set_uid(uid); rule.set_disabled(true); rules.push_back(rule); can_extend = false;
            continue;
        }
        if (line.rfind("#yg-policy ", 0) == 0) {
            pkg::IsolationPolicy policy;
            std::string decode_error;
            if (!can_extend || rules.empty()) {
                error = "extended policy has no preceding rule";
                return false;
            }
            if (!DecodeExtendedPolicy(line.substr(11), policy, &decode_error)) {
                error = "invalid extended policy: " + decode_error;
                return false;
            }
            if (policy.package_name() != rules.back().policy().package_name()) {
                error = "extended policy package differs from its rule";
                return false;
            }
            if (policy.user_id() != rules.back().policy().user_id()) {
                error = "extended policy user differs from its rule";
                return false;
            }
            if (policy.whitelist_dirs().size() != rules.back().policy().whitelist_dirs().size()) {
                error = "extended whitelist count differs: " +
                        std::to_string(policy.whitelist_dirs().size()) + " vs " +
                        std::to_string(rules.back().policy().whitelist_dirs().size());
                return false;
            }
            for (int i = 0; i < policy.whitelist_dirs_size(); ++i) {
                if (policy.whitelist_dirs(i) != rules.back().policy().whitelist_dirs(i)) {
                    error = "extended whitelist differs";
                    return false;
                }
            }
            *rules.back().mutable_policy() = policy;
            can_extend = false;
            continue;
        }
        if (line.empty() || line.front() == '#') continue;
        std::istringstream fields(line);
        pkg::ManagerRule rule;
        int uid = -1;
        std::string name, dir;
        if (!(fields >> uid >> name) || uid < 0 || uid % 100000 < 10000 || uid % 100000 >= 20000) { error = "invalid rule UID"; return false; }
        rule.set_uid(uid);
        rule.mutable_policy()->set_package_name(name);
        rule.mutable_policy()->set_user_id(uid / 100000);
        std::set<std::string> dirs;
        fields >> std::ws;
        while (fields.peek() != std::char_traits<char>::eof()) {
            if (!(fields >> std::quoted(dir))) {
                error = "invalid quoted whitelist directory"; return false;
            }
            const int next = fields.peek();
            if (next != std::char_traits<char>::eof() && !std::isspace(static_cast<unsigned char>(next))) {
                error = "invalid quoted whitelist separator"; return false;
            }
            if (!dirs.insert(dir).second) { error = "duplicate whitelist"; return false; }
            rule.mutable_policy()->add_whitelist_dirs(dir);
            fields >> std::ws;
        }
        error = ValidatePolicy(rule.policy());
        if (!error.empty() || !seen.emplace(uid, name).second || rules.size() >= 256) { if (error.empty()) error = "duplicate or excessive rules"; return false; }
        rules.push_back(rule);
        can_extend = true;
    }
    for (const auto& rule : rules) if (rule.policy().published_dirs_size()) { error = "runtime publication metadata cannot be stored"; return false; }
    for (const auto& consumer : rules) for (const auto& share : consumer.policy().shared_folders()) {
        for (const auto& owner : rules) {
            if (owner.policy().user_id() != consumer.policy().user_id() || owner.policy().package_name() != share.owner_package()) continue;
            for (const auto& white : owner.policy().whitelist_dirs()) if (ExportPathsOverlap(white, share.source_dir())) { error = "shared source overlaps owner's public directory"; return false; }
            for (const auto& other : owner.policy().shared_folders()) if (ExportPathsOverlap(other.target_dir(), share.source_dir())) { error = "chained shared folders are not supported"; return false; }
        }
    }
    return true;
}

}  // namespace core
}  // namespace yg
