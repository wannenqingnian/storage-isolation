// SPDX-License-Identifier: Apache-2.0
#ifndef YG_FILE_SERVICE_H
#define YG_FILE_SERVICE_H
#include "core/dispatcher.h"
namespace yg { namespace posix {
// Resolves only manager-owned app/public scopes; no arbitrary host file endpoint.
bool ResolveManagerFile(const std::string& data_root, const storage_isolation::v1::ManagerFileRequest& request,
                        bool writing, std::string& root, std::string& relative, std::string& error);
void RegisterFileHandlers(core::Dispatcher& dispatcher, const std::string& data_root);
} }
#endif
