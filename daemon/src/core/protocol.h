// SPDX-License-Identifier: Apache-2.0
//
// Thin wrapper around the generated protobuf types.
//
// The daemon links against protobuf-lite. Keeping every protobuf include in
// this header means the rest of the daemon can be built and unit tested with
// a minimal dependency surface.
#ifndef YG_CORE_PROTOCOL_H
#define YG_CORE_PROTOCOL_H

#include <cstdint>
#include <string>

#include "core/framing.h"
#include "proto/isolation.pb.h"

namespace yg {
namespace core {

// Protocol version carried in every Envelope. The daemon rejects envelopes
// with a different version so that an outdated manager app fails fast with
// STATUS_UNSUPPORTED_VERSION instead of misinterpreting payloads.
constexpr uint32_t kProtocolVersion = 1;

// Maximum accepted frame payload is defined in core/framing.h as
// yg::core::kMaxFrameSize and shared with the Kotlin client.

// Abstract namespace socket used by the manager app.
//
// The abstract namespace is used instead of a filesystem path because it
// needs no filesystem permissions and disappears with the process.
constexpr const char* kSocketName = "yg_storage_isolation";

// Returns true when `envelope` carries the protocol version this daemon
// understands.
bool IsSupportedVersion(const yg::storage_isolation::v1::Envelope& envelope);

// Serializes an envelope into the wire frame format.
std::string EncodeEnvelope(const yg::storage_isolation::v1::Envelope& envelope);

// Parses one frame payload into an envelope.
//
// Returns false when the payload is not a valid envelope; `error` then
// describes the failure.
bool DecodeEnvelope(const std::string& payload,
                    yg::storage_isolation::v1::Envelope& envelope,
                    std::string& error);

// Builds a response envelope that echoes the request id of `request`.
yg::storage_isolation::v1::Envelope MakeResponse(
    const yg::storage_isolation::v1::Envelope& request,
    yg::storage_isolation::v1::MsgType type,
    yg::storage_isolation::v1::Status status, const std::string& error_message);

// Builds a response envelope carrying a serialized sub-message.
yg::storage_isolation::v1::Envelope MakeResponse(
    const yg::storage_isolation::v1::Envelope& request,
    yg::storage_isolation::v1::MsgType type,
    yg::storage_isolation::v1::Status status,
    const google::protobuf::MessageLite& payload);

}  // namespace core
}  // namespace yg

#endif  // YG_CORE_PROTOCOL_H
