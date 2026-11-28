// SPDX-License-Identifier: Apache-2.0
#ifndef YG_ZYGISK_PROVIDER_HOOKS_H
#define YG_ZYGISK_PROVIDER_HOOKS_H

#include <jni.h>

#include "proto/isolation.pb.h"

namespace zygisk {
struct Api;
}

namespace yg {
bool InstallProviderHooks(zygisk::Api* api, JNIEnv* env, int uid,
                          const storage_isolation::v1::IsolationPolicy& policy);
}

#endif  // YG_ZYGISK_PROVIDER_HOOKS_H
