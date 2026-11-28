// SPDX-License-Identifier: Apache-2.0
#include "posix/paths.h"

namespace yg {
namespace posix {

bool SplitEmulatedPath(const std::string& path, std::string& user, std::string& suffix) {
    size_t start = 0;
    bool explicit_user = false;
    if (path.rfind("/storage/emulated/", 0) == 0) start = 18;
    else if (path.rfind("/mnt/user/", 0) == 0) { start = 10; explicit_user = true; }
    else return false;
    size_t end = path.find('/', start);
    const auto id = path.substr(start, end - start);
    if (id.empty() || id.size() > 5 || id.find_first_not_of("0123456789") != std::string::npos ||
        (id.size() > 1 && id.front() == '0') || std::stoi(id) > 21474) return false;
    if (explicit_user) {
        const auto marker = "/emulated/" + id;
        if (end == std::string::npos || path.compare(end, marker.size(), marker) != 0) return false;
        end += marker.size();
        if (end < path.size() && path[end] != '/') return false;
    }
    user = id;
    suffix = end == std::string::npos ? "" : path.substr(end);
    return true;
}

std::string IsolationDir(const std::string& data_root, int32_t user_id,
                         const std::string& package_name) {
    std::string path = data_root;
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    path += "isolated/";
    path += std::to_string(user_id);
    path.push_back('/');
    path += package_name;
    return path;
}

std::string TransactionsDir(const std::string& data_root) {
    std::string path = data_root;
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    path += "transactions";
    return path;
}

std::string TmpDir(const std::string& data_root) {
    std::string path = data_root;
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    path += "tmp";
    return path;
}

}  // namespace posix
}  // namespace yg
