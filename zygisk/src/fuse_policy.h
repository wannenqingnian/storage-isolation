// SPDX-License-Identifier: Apache-2.0
#ifndef YG_ZYGISK_FUSE_POLICY_H
#define YG_ZYGISK_FUSE_POLICY_H

#include <cstdint>
#include <string>
#include <vector>

#include "proto/isolation.pb.h"

namespace yg {

struct FuseRule {
    int32_t uid = 0;
    storage_isolation::v1::IsolationPolicy policy;
};

using FusePolicySet = std::vector<FuseRule>;

bool IsMediaProviderPackage(const std::string& package_name);
bool IsDefaultIgnorableCodePoint(uint32_t value);
bool HasDefaultIgnorable(const std::string& value);
std::string RemoveDefaultIgnorable(const std::string& value);

// Normalizes any supported Android storage alias to a path relative to the
// user's shared storage. Absolute aliases must belong to user_id.
bool NormalizeFuseStoragePath(const std::string& path, int32_t user_id,
                              std::string* relative);

// Returns true when at least one enabled policy for caller_uid permits path.
// Explicit mappings and readonly directories are considered by the shared
// policy evaluator; provider target directories are specific to FUSE.
bool FuseStorageAccessAllowed(const FusePolicySet& rules, int32_t caller_uid,
                              const std::string& path, std::string* reason = nullptr,
                              const std::string& caller_package = std::string());

bool IsPrivateOwnerSqlitePath(const std::string& path, int32_t user_id,
                              std::string* owner_package = nullptr,
                              std::string* relative = nullptr);
bool PrivateOwnerSqliteAccessAllowed(const FusePolicySet& rules, int32_t caller_uid,
                                     const std::string& path,
                                     const std::string& caller_package = std::string());
bool FuseNeedsUserspace(const FusePolicySet& rules, int32_t caller_uid,
                        const std::string& path,
                        const std::string& caller_package = std::string());

}  // namespace yg

#endif  // YG_ZYGISK_FUSE_POLICY_H
