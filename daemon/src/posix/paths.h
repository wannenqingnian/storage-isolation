// SPDX-License-Identifier: Apache-2.0
//
// Filesystem layout of the daemon's data root.
//
// The default root lives under /data/adb, which is outside every mount the
// isolation engine touches. The root is configurable so tests can point the
// daemon at a throwaway directory.
#ifndef YG_POSIX_PATHS_H
#define YG_POSIX_PATHS_H

#include <string>

namespace yg {
namespace posix {

constexpr const char* kDefaultDataRoot = "/data/adb/storage-isolation";

// <root>/isolated/<user>/<package>
std::string IsolationDir(const std::string& data_root, int32_t user_id,
                         const std::string& package_name);

// <root>/transactions
std::string TransactionsDir(const std::string& data_root);

// <root>/tmp
std::string TmpDir(const std::string& data_root);

// Recognize the public FUSE view and the explicit per-user FUSE view.
bool SplitEmulatedPath(const std::string& path, std::string& user, std::string& suffix);

// Default path of the mount worker executable. The daemon passes the real
// path through --worker-path.
constexpr const char* kDefaultWorkerPath = "/data/adb/storage-isolation/bin/mount-worker";

}  // namespace posix
}  // namespace yg

#endif  // YG_POSIX_PATHS_H
