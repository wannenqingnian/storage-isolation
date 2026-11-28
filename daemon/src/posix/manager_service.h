// SPDX-License-Identifier: Apache-2.0
#ifndef YG_POSIX_MANAGER_SERVICE_H
#define YG_POSIX_MANAGER_SERVICE_H
#include "core/dispatcher.h"
namespace yg {
namespace posix {
void RegisterManagerHandlers(core::Dispatcher& dispatcher, const std::string& data_root, int manager_uid = 0);
}  // namespace posix
}  // namespace yg
#endif
