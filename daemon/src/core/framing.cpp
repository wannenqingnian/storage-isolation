// SPDX-License-Identifier: Apache-2.0
#include "core/framing.h"

#include <cstring>

namespace yg {
namespace core {

namespace {

void AppendUint32LE(std::string& out, uint32_t value) {
    out.push_back(static_cast<char>(value & 0xFFu));
    out.push_back(static_cast<char>((value >> 8) & 0xFFu));
    out.push_back(static_cast<char>((value >> 16) & 0xFFu));
    out.push_back(static_cast<char>((value >> 24) & 0xFFu));
}

uint32_t ReadUint32LE(const char* p) {
    return static_cast<uint32_t>(static_cast<unsigned char>(p[0])) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[2])) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[3])) << 24);
}

}  // namespace

std::string EncodeFrame(const std::string& payload) {
    std::string out;
    out.reserve(kFrameHeaderSize + payload.size());
    AppendUint32LE(out, static_cast<uint32_t>(payload.size()));
    out.append(payload);
    return out;
}

FrameDecoder::Status FrameDecoder::Feed(const char* data, size_t length,
                                        std::string& out_payload,
                                        std::string& error) {
    out_payload.clear();

    if (data != nullptr && length > 0) {
        buffer_.append(data, length);
    }

    // Guard against unbounded growth when the peer never completes a frame.
    if (buffer_.size() > kFrameHeaderSize + static_cast<size_t>(kMaxFrameSize)) {
        error = "frame buffer exceeds limit without a complete frame";
        buffer_.clear();
        return Status::kError;
    }

    if (buffer_.size() < kFrameHeaderSize) {
        return Status::kNeedMore;
    }

    const uint32_t frame_size = ReadUint32LE(buffer_.data());
    if (frame_size > kMaxFrameSize) {
        error = "declared frame size " + std::to_string(frame_size) +
                " exceeds limit " + std::to_string(kMaxFrameSize);
        buffer_.clear();
        return Status::kError;
    }
    if (frame_size > max_frame_seen_) {
        max_frame_seen_ = frame_size;
    }

    if (buffer_.size() < kFrameHeaderSize + frame_size) {
        return Status::kNeedMore;
    }

    out_payload.assign(buffer_, kFrameHeaderSize, frame_size);
    buffer_.erase(0, kFrameHeaderSize + frame_size);
    return Status::kFrame;
}

void FrameDecoder::Reset() { buffer_.clear(); }

}  // namespace core
}  // namespace yg
