// SPDX-License-Identifier: Apache-2.0
#include "test_harness.h"

#include "core/framing.h"

namespace yg {
namespace tests {

int RunFramingTests() {
    using core::EncodeFrame;
    using core::FrameDecoder;

    // A single frame is decoded in one piece.
    {
        FrameDecoder decoder;
        std::string payload;
        std::string error;
        const std::string frame = EncodeFrame("hello");
        const auto status = decoder.Feed(frame.data(), frame.size(), payload, error);
        EXPECT_TRUE(status == FrameDecoder::Status::kFrame);
        EXPECT_EQ_STR(payload, "hello");
        EXPECT_EQ(decoder.buffered(), static_cast<size_t>(0));
    }

    // A frame split across several feeds is buffered until complete.
    {
        FrameDecoder decoder;
        std::string payload;
        std::string error;
        const std::string frame = EncodeFrame("split-me");

        EXPECT_TRUE(decoder.Feed(frame.data(), 2, payload, error) ==
                    FrameDecoder::Status::kNeedMore);
        EXPECT_TRUE(decoder.Feed(frame.data() + 2, 3, payload, error) ==
                    FrameDecoder::Status::kNeedMore);
        EXPECT_TRUE(decoder.Feed(frame.data() + 5, frame.size() - 5, payload, error) ==
                    FrameDecoder::Status::kFrame);
        EXPECT_EQ_STR(payload, "split-me");
    }

    // Two frames delivered in one buffer are returned one at a time.
    {
        FrameDecoder decoder;
        std::string payload;
        std::string error;
        std::string buffer = EncodeFrame("first");
        buffer += EncodeFrame("second");

        EXPECT_TRUE(decoder.Feed(buffer.data(), buffer.size(), payload, error) ==
                    FrameDecoder::Status::kFrame);
        EXPECT_EQ_STR(payload, "first");
        EXPECT_TRUE(decoder.Feed(nullptr, 0, payload, error) ==
                    FrameDecoder::Status::kFrame);
        EXPECT_EQ_STR(payload, "second");
        EXPECT_TRUE(decoder.Feed(nullptr, 0, payload, error) ==
                    FrameDecoder::Status::kNeedMore);
    }

    // The length prefix is little endian.
    {
        const std::string frame = EncodeFrame("x");
        EXPECT_EQ(static_cast<size_t>(5), frame.size());
        EXPECT_EQ(static_cast<int>(frame[0]), 1);
        EXPECT_EQ(static_cast<int>(frame[1]), 0);
        EXPECT_EQ(static_cast<int>(frame[2]), 0);
        EXPECT_EQ(static_cast<int>(frame[3]), 0);
    }

    // A frame larger than the limit is rejected instead of being buffered.
    {
        FrameDecoder decoder;
        std::string payload;
        std::string error;
        std::string header;
        header.push_back(static_cast<char>(0xFF));
        header.push_back(static_cast<char>(0xFF));
        header.push_back(static_cast<char>(0xFF));
        header.push_back(static_cast<char>(0xFF));
        const auto status = decoder.Feed(header.data(), header.size(), payload, error);
        EXPECT_TRUE(status == FrameDecoder::Status::kError);
        EXPECT_FALSE(error.empty());
    }

    // An empty payload is a valid frame.
    {
        FrameDecoder decoder;
        std::string payload;
        std::string error;
        const std::string frame = EncodeFrame("");
        EXPECT_TRUE(decoder.Feed(frame.data(), frame.size(), payload, error) ==
                    FrameDecoder::Status::kFrame);
        EXPECT_TRUE(payload.empty());
    }

    // Reset drops buffered bytes.
    {
        FrameDecoder decoder;
        std::string payload;
        std::string error;
        const std::string frame = EncodeFrame("partial-frame");
        decoder.Feed(frame.data(), 4, payload, error);
        EXPECT_TRUE(decoder.buffered() > 0);
        decoder.Reset();
        EXPECT_EQ(decoder.buffered(), static_cast<size_t>(0));
    }

    return yg::tests::failure_count();
}

}  // namespace tests
}  // namespace yg
