// SPDX-License-Identifier: Apache-2.0
#ifndef YG_ZYGISK_FUSE_HOOKS_H
#define YG_ZYGISK_FUSE_HOOKS_H

#include <string>
#include "fuse_policy.h"
#include "zygisk.hpp"

namespace yg {

// Starts a deferred installer in MediaProvider. Returns true when the worker
// was scheduled and the module must remain loaded.
bool InstallFuseFixer(zygisk::Api* api, FusePolicySet rules,
                      bool zero_width_fixer_enabled,
                      bool fixer_enabled = true,
                      std::string app_data_dir = {});

}  // namespace yg

#endif  // YG_ZYGISK_FUSE_HOOKS_H
