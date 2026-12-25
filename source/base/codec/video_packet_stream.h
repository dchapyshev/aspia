//
// Aspia Project
// Copyright (C) 2016-2026 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#ifndef BASE_CODEC_VIDEO_PACKET_STREAM_H
#define BASE_CODEC_VIDEO_PACKET_STREAM_H

#include <algorithm>
#include <cstdint>
#include <string>

#include "proto/desktop_video.h"

// An incompressible 1080p RGB key frame can exceed the transport's 5 MiB message limit.
// Preserve the original message for small frames and send bounded, ordered pieces for larger
// frames. Only the last fragment carries packet metadata. No transport limits are changed.
class VideoPacketStream
{
public:
    static constexpr size_t kPieceSize = 512 * 1024;
    static constexpr size_t kSinglePacketLimit = 5 * 1024 * 1024 - 4096;
    static constexpr size_t kMaxFrameSize = 64 * 1024 * 1024;

    enum class Result { WAITING, COMPLETE, INVALID };

    template<typename Send>
    static bool split(proto::video::Packet& packet, uint32_t id, const Send& send)
    {
        const size_t size = packet.data().size();
        if (!size || size > kMaxFrameSize ||
            packet.ByteSizeLong() - size > kSinglePacketLimit - kPieceSize)
            return false;

        std::string data;
        data.swap(*packet.mutable_data());
        proto::video::HostToClient message;
        auto* part = message.mutable_fragment();
        part->set_frame_id(id);
        part->set_total_size(static_cast<uint32_t>(size));
        for (size_t offset = 0; offset < size; offset += kPieceSize)
        {
            const size_t count = std::min(kPieceSize, size - offset);
            part->set_offset(static_cast<uint32_t>(offset));
            part->set_data(data.data() + offset, count);
            if (offset + count == size)
                message.mutable_packet()->CopyFrom(packet);
            send(message);
        }
        data.swap(*packet.mutable_data());
        return true;
    }

    // The caller only supplies messages containing a fragment. A new frame may supersede an
    // incomplete one after a pause or reconnect. Never preallocate a peer-declared size.
    Result append(proto::video::HostToClient& message)
    {
        const auto& part = message.fragment();
        if (!part.offset())
        {
            reset();
            frame_id_ = part.frame_id();
            total_size_ = part.total_size();
        }

        const auto& bytes = part.data();
        const bool last = data_.size() + bytes.size() == total_size_;
        if (!total_size_ || total_size_ > kMaxFrameSize || part.frame_id() != frame_id_ ||
            part.total_size() != total_size_ || part.offset() != data_.size() ||
            bytes.empty() || bytes.size() > kPieceSize || data_.size() + bytes.size() > total_size_ ||
            (!last && bytes.size() != kPieceSize) || message.has_metrics() ||
            message.has_packet() != last || !message.packet().data().empty())
        {
            reset();
            return Result::INVALID;
        }

        data_.append(bytes);
        if (!last)
            return Result::WAITING;

        data_.swap(*message.mutable_packet()->mutable_data());
        reset();
        return Result::COMPLETE;
    }

    void reset()
    {
        frame_id_ = 0;
        total_size_ = 0;
        std::string().swap(data_);
    }

private:
    uint32_t frame_id_ = 0;
    uint32_t total_size_ = 0;
    std::string data_;
};

#endif // BASE_CODEC_VIDEO_PACKET_STREAM_H
