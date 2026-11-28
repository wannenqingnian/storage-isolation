// SPDX-License-Identifier: Apache-2.0
#include "test_harness.h"

#include "core/dispatcher.h"
#include "core/protocol.h"

namespace yg {
namespace tests {

namespace pkg = yg::storage_isolation::v1;

namespace {

pkg::Envelope MakeRequest(pkg::MsgType type, uint64_t request_id) {
    pkg::Envelope request;
    request.set_protocol_version(core::kProtocolVersion);
    request.set_request_id(request_id);
    request.set_type(type);
    return request;
}

}  // namespace

int RunDispatcherTests() {
    core::Dispatcher dispatcher;

    // A handler is registered and produces a response with the request id
    // echoed back.
    EXPECT_TRUE(dispatcher.Register(
        pkg::MSG_PING, [](const pkg::Envelope& request, pkg::Envelope& out) -> bool {
            out = core::MakeResponse(request, pkg::MSG_PONG, pkg::STATUS_OK,
                                      "pong");
            return true;
        }));
    EXPECT_TRUE(dispatcher.HasHandler(pkg::MSG_PING));
    EXPECT_FALSE(dispatcher.HasHandler(pkg::MSG_GET_STATUS));

    // Registering the same type twice is rejected.
    EXPECT_FALSE(dispatcher.Register(
        pkg::MSG_PING, [](const pkg::Envelope&, pkg::Envelope&) -> bool { return false; }));

    {
        const pkg::Envelope request = MakeRequest(pkg::MSG_PING, 42);
        const pkg::Envelope response = dispatcher.Dispatch(request);
        EXPECT_TRUE(response.type() == pkg::MSG_PONG);
        EXPECT_TRUE(response.status() == pkg::STATUS_OK);
        EXPECT_EQ(response.request_id(), static_cast<uint64_t>(42));
        EXPECT_EQ_STR(response.error_message(), "pong");
        EXPECT_EQ(response.protocol_version(), core::kProtocolVersion);
    }

    // An unknown message type is answered with STATUS_BAD_REQUEST.
    {
        const pkg::Envelope request = MakeRequest(pkg::MSG_LIST_POLICIES, 7);
        const pkg::Envelope response = dispatcher.Dispatch(request);
        EXPECT_TRUE(response.status() == pkg::STATUS_BAD_REQUEST);
        EXPECT_EQ(response.request_id(), static_cast<uint64_t>(7));
        EXPECT_FALSE(response.error_message().empty());
    }

    // A handler that reports failure produces STATUS_BAD_REQUEST.
    {
        core::Dispatcher rejecting;
        rejecting.Register(
            pkg::MSG_HELLO, [](const pkg::Envelope&, pkg::Envelope&) -> bool { return false; });
        const pkg::Envelope request = MakeRequest(pkg::MSG_HELLO, 1);
        const pkg::Envelope response = rejecting.Dispatch(request);
        EXPECT_TRUE(response.status() == pkg::STATUS_BAD_REQUEST);
    }

    return yg::tests::failure_count();
}

int RunProtocolTests() {
    // An envelope survives a serialize/parse round trip.
    {
        pkg::Envelope envelope;
        envelope.set_protocol_version(core::kProtocolVersion);
        envelope.set_request_id(1234567890123ull);
        envelope.set_type(pkg::MSG_HELLO);
        envelope.set_status(pkg::STATUS_OK);
        envelope.set_error_message("some error");

        pkg::HelloRequest hello;
        hello.set_client_name("manager");
        hello.set_client_version("0.1.0");
        hello.set_min_protocol_version(1);
        envelope.set_payload(hello.SerializeAsString());

        std::string payload;
        EXPECT_TRUE(envelope.SerializeToString(&payload));

        pkg::Envelope parsed;
        std::string error;
        EXPECT_TRUE(core::DecodeEnvelope(payload, parsed, error));
        EXPECT_TRUE(error.empty());
        EXPECT_EQ(parsed.protocol_version(), core::kProtocolVersion);
        EXPECT_EQ(parsed.request_id(), static_cast<uint64_t>(1234567890123ull));
        EXPECT_TRUE(parsed.type() == pkg::MSG_HELLO);
        EXPECT_EQ_STR(parsed.error_message(), "some error");
        EXPECT_TRUE(core::IsSupportedVersion(parsed));

        pkg::HelloRequest decoded_hello;
        EXPECT_TRUE(decoded_hello.ParseFromString(parsed.payload()));
        EXPECT_EQ_STR(decoded_hello.client_name(), "manager");
        EXPECT_EQ_STR(decoded_hello.client_version(), "0.1.0");
    }

    // An empty payload is rejected.
    {
        pkg::Envelope parsed;
        std::string error;
        EXPECT_FALSE(core::DecodeEnvelope(std::string(), parsed, error));
        EXPECT_FALSE(error.empty());
    }

    // Garbage is rejected.
    {
        pkg::Envelope parsed;
        std::string error;
        const std::string garbage = "\xFF\xFF\xFF\xFF\xFF";
        EXPECT_FALSE(core::DecodeEnvelope(garbage, parsed, error));
        EXPECT_FALSE(error.empty());
    }

    // A response echoes the request id and carries the payload.
    {
        const pkg::Envelope request = MakeRequest(pkg::MSG_PING, 99);
        pkg::Pong pong;
        pong.set_client_time_ms(1000);
        pong.set_daemon_time_ms(1005);
        const pkg::Envelope response =
            core::MakeResponse(request, pkg::MSG_PONG, pkg::STATUS_OK, pong);
        EXPECT_EQ(response.request_id(), static_cast<uint64_t>(99));
        EXPECT_TRUE(response.type() == pkg::MSG_PONG);

        pkg::Pong decoded;
        EXPECT_TRUE(decoded.ParseFromString(response.payload()));
        EXPECT_EQ(decoded.client_time_ms(), static_cast<int64_t>(1000));
        EXPECT_EQ(decoded.daemon_time_ms(), static_cast<int64_t>(1005));
    }

    return yg::tests::failure_count();
}

}  // namespace tests
}  // namespace yg
