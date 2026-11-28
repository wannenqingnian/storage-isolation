// SPDX-License-Identifier: Apache-2.0
//
// Frame codec for the daemon IPC channel.
//
// Wire format (see docs/protocol.md):
//   uint32 little-endian byte-length, followed by exactly that many payload
//   bytes. The payload is a serialized yg.storage_isolation.v1.Envelope.
//
// This header is intentionally free of OS headers so it can be unit tested on
// a host toolchain without pulling in Android or protobuf.
#ifndef YG_CORE_FRAMING_H
#define YG_CORE_FRAMING_H

#include <cstddef>
#include <cstdint>
#include <string>

namespace yg {
namespace core {

// Hard limit for a single frame payload. Anything larger is a protocol
// violation and terminates the connection instead of being buffered.
constexpr uint32_t kMaxFrameSize = 4u * 1024u * 1024u;

// Length of the fixed header in bytes.
constexpr size_t kFrameHeaderSize = 4;

// Serializes `payload` into a length prefixed frame.
std::string EncodeFrame(const std::string& payload);

// Incremental frame decoder.
//
// Feed() consumes as much of `data` as possible and appends at most one
// complete payload to `out_payload`. It returns:
//   true  - a frame was produced (or more bytes are needed)
//   false - the stream is broken; `error` describes the reason.
//
// A decoder that returned false must not be fed again.
class FrameDecoder {
public:
    // Appends bytes and extracts one frame if available.
    //
    // Returns kNeedMore when the buffer holds an incomplete frame, kFrame when
    // a complete frame was written to `out_payload`, and kError on protocol
    // violation. `out_payload` is cleared before use.
    enum class Status { kNeedMore, kFrame, kError };

    Status Feed(const char* data, size_t length, std::string& out_payload,
                std::string& error);

    // Discards all buffered bytes.
    void Reset();

    // Number of bytes currently buffered but not yet consumed.
    size_t buffered() const { return buffer_.size(); }

    // Largest frame payload observed so far, for diagnostics.
    uint32_t max_frame_seen() const { return max_frame_seen_; }

private:
    std::string buffer_;
    uint32_t max_frame_seen_ = 0;
};

}  // namespace core
}  // namespace yg

#endif  // YG_CORE_FRAMING_H
