// SPDX-License-Identifier: Apache-2.0
#include "hidden_redirect.h"

#include <vector>

#include "core/monitor.h"
#include "core/policy.h"

namespace yg {
namespace {

bool IsDotSegment(std::string_view seg) {
    return seg.size() >= 2 && seg[0] == '.' && seg != "..";
}

bool IsExemptHiddenSegment(std::string_view seg) {
    return seg == ".nomedia" || seg == ".RENAME_TMP" || seg == kHiddenRedirectDir;
}

std::vector<std::string_view> SplitSegments(std::string_view rel) {
    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos < rel.size()) {
        while (pos < rel.size() && rel[pos] == '/') ++pos;
        if (pos >= rel.size()) break;
        const size_t start = pos;
        while (pos < rel.size() && rel[pos] != '/') ++pos;
        parts.push_back(rel.substr(start, pos - start));
    }
    return parts;
}

}  // namespace

HiddenRedirectDecision EvaluateHiddenDirRedirect(
    const storage_isolation::v1::IsolationPolicy& policy,
    std::string_view public_root,
    std::string_view resolved_path,
    HiddenPathOp op) {
    HiddenRedirectDecision decision;
    if (!policy.redirect_hidden_dirs() || public_root.empty() ||
        resolved_path.size() <= public_root.size() + 1) {
        return decision;
    }
    if (resolved_path.compare(0, public_root.size(), public_root) != 0 ||
        resolved_path[public_root.size()] != '/') {
        return decision;
    }

    const std::string_view rel = resolved_path.substr(public_root.size() + 1);
    const auto parts = SplitSegments(rel);
    if (parts.size() < 2) {
        // Top-level entries (e.g. `.SLOGAN`) are already handled by mount
        // namespace isolation; we only redirect dot-prefixed subdirectories
        // inside whitelisted public directories.
        return decision;
    }
    if (parts[0] == kHiddenRedirectDir) {
        return decision;
    }

    const std::string rel_str(rel);
    if (core::IsAppPrivateRelativePath(rel_str, policy.package_name())) {
        return decision;
    }
    if (!core::PolicyAllowsRelativePath(policy, rel_str)) {
        return decision;
    }

    // Check intermediate directory segments (index 1 .. size - 2).
    bool has_intermediate_hidden_dir = false;
    for (size_t i = 1; i + 1 < parts.size(); ++i) {
        if (IsDotSegment(parts[i])) {
            if (IsExemptHiddenSegment(parts[i])) return decision;
            has_intermediate_hidden_dir = true;
            break;
        }
    }

    const std::string_view last = parts.back();
    const bool last_is_hidden = IsDotSegment(last);
    if (!has_intermediate_hidden_dir) {
        if (!last_is_hidden || IsExemptHiddenSegment(last)) {
            return decision;
        }
        if (op == HiddenPathOp::kGeneral) {
            decision.only_if_redirected_exists = true;
        }
    }

    decision.should_redirect = true;
    decision.target_path.reserve(public_root.size() + 1 +
                                 std::string_view(kHiddenRedirectDir).size() + 1 + rel.size());
    decision.target_path.append(public_root);
    decision.target_path.push_back('/');
    decision.target_path.append(kHiddenRedirectDir);
    decision.target_path.push_back('/');
    decision.target_path.append(rel);
    return decision;
}

}  // namespace yg
