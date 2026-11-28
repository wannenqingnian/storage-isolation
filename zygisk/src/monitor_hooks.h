// SPDX-License-Identifier: Apache-2.0
#ifndef YG_MONITOR_HOOKS_H
#define YG_MONITOR_HOOKS_H
#include <sys/types.h>
#include "zygisk.hpp"
#include "proto/isolation.pb.h"
namespace yg {
bool InstallMonitorHooks(zygisk::Api* api, JNIEnv* env, const char* app_data, int uid,
                         uint64_t starttime, bool isolated,
                         const storage_isolation::v1::IsolationPolicy& policy,
                         bool capture = true);
void RecordProviderOperation(const char* operation, const char* uri, const char* target,
                             bool success, int error);
}
#endif
