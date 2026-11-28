// SPDX-License-Identifier: Apache-2.0
#include "core/protocol.h"

#include "core/framing.h"

namespace yg {
namespace core {

namespace pkg = yg::storage_isolation::v1;

bool IsSupportedVersion(const pkg::Envelope& envelope) {
    return envelope.protocol_version() == kProtocolVersion;
}

std::string EncodeEnvelope(const pkg::Envelope& envelope) {
    std::string payload;
    if (!envelope.SerializeToString(&payload)) {
        return std::string();
    }
    return EncodeFrame(payload);
}

bool DecodeEnvelope(const std::string& payload, pkg::Envelope& envelope,
                    std::string& error) {
    if (payload.empty()) {
        error = "empty envelope payload";
        return false;
    }
    if (!envelope.ParseFromString(payload)) {
        error = "malformed envelope payload";
        return false;
    }
    return true;
}

pkg::Envelope MakeResponse(const pkg::Envelope& request, pkg::MsgType type,
                            pkg::Status status, const std::string& error_message) {
    pkg::Envelope response;
    response.set_protocol_version(kProtocolVersion);
    response.set_request_id(request.request_id());
    response.set_type(type);
    response.set_status(status);
    if (!error_message.empty()) {
        response.set_error_message(error_message);
    }
    return response;
}

pkg::Envelope MakeResponse(const pkg::Envelope& request, pkg::MsgType type,
                            pkg::Status status,
                            const google::protobuf::MessageLite& payload) {
    pkg::Envelope response = MakeResponse(request, type, status, std::string());
    std::string serialized;
    if (payload.SerializeToString(&serialized)) {
        response.set_payload(serialized);
    }
    return response;
}

}  // namespace core
}  // namespace yg
