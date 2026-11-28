// SPDX-License-Identifier: Apache-2.0
//
// Isolation policy validation.
//
// A policy touches the mount table of a target process, so every string in
// it is validated before it is ever used in a mount(2) call. The rules are
// deliberately strict: only what is explicitly allowed passes.
#ifndef YG_CORE_POLICY_H
#define YG_CORE_POLICY_H

#include <string>
#include <vector>

#include "proto/isolation.pb.h"

namespace yg {
namespace core {

// Validates one whitelist directory name.
//
// Rules:
//   * non empty
//   * relative: no leading '/', no backslash
//   * no "." or ".." components
//   * no empty components ("a//b")
//   * no control characters or NUL
//   * the name must not itself escape into the isolation metadata area
//     (starting with '.yg-')
std::string ValidateWhitelistDir(const std::string& dir);

// A path rule is a relative directory optionally prefixed with `!` (exclude)
// and may use `*` / `?` within path components.
bool HasPathWildcard(const std::string& path);
bool PathPatternMatches(const std::string& pattern, const std::string& path);
bool PolicyAllowsRelativePath(
    const yg::storage_isolation::v1::IsolationPolicy& policy,
    const std::string& relative_path, bool navigation = false);
bool PolicyPathIsReadOnly(
    const yg::storage_isolation::v1::IsolationPolicy& policy, const std::string& relative_path);
bool PolicyAllowsWritableRelativePath(
    const yg::storage_isolation::v1::IsolationPolicy& policy,
    const std::string& relative_path);

// Validates a provider redirect target recorded by the Zygisk module.
// Relative paths and file/content URIs are accepted, but dot components,
// encoded separators, NUL bytes, and encoded traversal components are not.
bool IsSafeProviderTarget(const std::string& target);

// Validates a package name.
//
// Android package names are Java identifiers joined by dots.
std::string ValidatePackageName(const std::string& package_name);

// Validates a whole policy. Returns an empty string when the policy is
// accepted, otherwise a human readable reason.
std::string ValidatePolicy(const yg::storage_isolation::v1::IsolationPolicy& policy);

// The canonical location of the isolation directory for one policy.
//
// The root is intentionally outside the mount tree that gets overwritten:
// see docs/architecture.md section 6 for the reasoning.
std::string IsolationDirFor(const std::string& data_root,
                            const yg::storage_isolation::v1::IsolationPolicy& policy);
std::string EncodeExtendedPolicy(const yg::storage_isolation::v1::IsolationPolicy& policy);
bool DecodeExtendedPolicy(const std::string& hex, yg::storage_isolation::v1::IsolationPolicy& policy,
                          std::string* error = nullptr);
bool ParseStoredRules(const std::string& text, std::vector<yg::storage_isolation::v1::ManagerRule>& rules,
                      std::string& error);

}  // namespace core
}  // namespace yg

#endif  // YG_CORE_POLICY_H
