// SPDX-License-Identifier: Apache-2.0
//
// Request dispatcher.
//
// The dispatcher is deliberately transport agnostic: it takes a decoded
// envelope and returns a response envelope. That keeps the request routing
// logic unit testable without a socket.
#ifndef YG_CORE_DISPATCHER_H
#define YG_CORE_DISPATCHER_H

#include <functional>
#include <map>
#include <string>

#include "core/protocol.h"

namespace yg {
namespace core {

// Handler for one request type.
//
// Returns true when the request was handled. The handler must fill `out`
// with the response envelope. Returning false makes the dispatcher produce
// STATUS_BAD_REQUEST.
using RequestHandler = std::function<bool(const yg::storage_isolation::v1::Envelope& request,
                                          yg::storage_isolation::v1::Envelope& out)>;

class Dispatcher {
public:
    // Registers a handler. The first registration for a type wins so that a
    // caller cannot silently replace the built-in handlers.
    bool Register(yg::storage_isolation::v1::MsgType type, RequestHandler handler);

    // Dispatches one request.
    //
    // Always returns a response envelope with the request id echoed back.
    // Unknown types, malformed payloads and handler errors are mapped to the
    // matching Status value.
    yg::storage_isolation::v1::Envelope Dispatch(
        const yg::storage_isolation::v1::Envelope& request) const;

    // True when a handler is registered for `type`.
    bool HasHandler(yg::storage_isolation::v1::MsgType type) const;

private:
    std::map<int, RequestHandler> handlers_;
};

}  // namespace core
}  // namespace yg

#endif  // YG_CORE_DISPATCHER_H
