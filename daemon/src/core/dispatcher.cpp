// SPDX-License-Identifier: Apache-2.0
#include "core/dispatcher.h"

namespace yg {
namespace core {

namespace pkg = yg::storage_isolation::v1;

bool Dispatcher::Register(pkg::MsgType type, RequestHandler handler) {
    const int key = static_cast<int>(type);
    if (handlers_.find(key) != handlers_.end()) {
        return false;
    }
    handlers_.emplace(key, std::move(handler));
    return true;
}

bool Dispatcher::HasHandler(pkg::MsgType type) const {
    return handlers_.find(static_cast<int>(type)) != handlers_.end();
}

pkg::Envelope Dispatcher::Dispatch(const pkg::Envelope& request) const {
    const auto it = handlers_.find(static_cast<int>(request.type()));
    if (it == handlers_.end()) {
        return MakeResponse(request, request.type(), pkg::STATUS_BAD_REQUEST,
                            "no handler for message type");
    }

    pkg::Envelope response;
    if (!it->second(request, response)) {
        return MakeResponse(request, request.type(), pkg::STATUS_BAD_REQUEST,
                            "handler rejected request");
    }

    // The handler may not change the protocol version or the request id.
    response.set_protocol_version(kProtocolVersion);
    response.set_request_id(request.request_id());
    return response;
}

}  // namespace core
}  // namespace yg
