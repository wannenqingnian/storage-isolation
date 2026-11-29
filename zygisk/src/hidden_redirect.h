// SPDX-License-Identifier: Apache-2.0
#ifndef YG_ZYGISK_HIDDEN_REDIRECT_H
#define YG_ZYGISK_HIDDEN_REDIRECT_H

#include <string>
#include <string_view>

#include "proto/isolation.pb.h"

namespace yg {

inline constexpr const char* kHiddenRedirectDir = ".yg-hidden";

enum class HiddenPathOp {
    kMkdir,
    kGeneral,
};

struct HiddenRedirectDecision {
    bool should_redirect = false;
    // When true (kGeneral targeting a trailing dot segment such as
    // `Pictures/.cache`), the caller should redirect only if the target
    // already exists inside `.yg-hidden` (or is a directory check that has no
    // real public entry). This avoids redirecting ordinary hidden files such as
    // `.nomedia` created directly under a whitelisted directory.
    bool only_if_redirected_exists = false;
    std::string target_path;
};

HiddenRedirectDecision EvaluateHiddenDirRedirect(
    const storage_isolation::v1::IsolationPolicy& policy,
    std::string_view public_root,
    std::string_view resolved_path,
    HiddenPathOp op);

}  // namespace yg

#endif  // YG_ZYGISK_HIDDEN_REDIRECT_H
