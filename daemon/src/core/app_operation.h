// SPDX-License-Identifier: Apache-2.0
#ifndef YG_APP_OPERATION_H
#define YG_APP_OPERATION_H
#include <cstdint>
namespace yg {
// Local app-owned queue, not a kernel audit trail. Fixed frames keep reads bounded.
struct AppOperation {
    uint32_t magic = 0x59474d31;
    uint32_t size = sizeof(AppOperation);
    int64_t timestamp_ms = 0;
    uint64_t starttime = 0;
    int32_t error = 0;
    uint32_t flags = 0; // 1 success, 2 isolated, 4 directory
    char operation[32]{};
    char path[1024]{};
    char target[1024]{};
    char resolved[1024]{};
};

// MediaProvider FUSE-layer observation queue, attributed by kernel fuse_req_ctx.
struct FuseOperation {
    uint32_t magic = 0x59474631;
    uint32_t size = sizeof(FuseOperation);
    int64_t timestamp_ms = 0;
    int32_t uid = 0;
    int32_t pid = 0;
    int32_t error = 0;
    uint32_t flags = 0; // 1 success, 4 directory
    char operation[32]{};
    char path[1024]{};
    char target[1024]{};
};
}
#endif
