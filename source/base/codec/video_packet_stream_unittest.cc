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

#include "base/codec/video_packet_stream.h"

#include <gtest/gtest.h>

namespace {

using Message = proto::video::HostToClient;
using Result = VideoPacketStream::Result;
constexpr uint32_t kPiece = VideoPacketStream::kPieceSize;

//--------------------------------------------------------------------------------------------------
Message fragment(uint32_t offset, uint32_t length, uint32_t total = kPiece + 1)
{
    Message message;
    auto* part = message.mutable_fragment();
    part->set_frame_id(42);
    part->set_offset(offset);
    part->set_total_size(total);
    part->set_data(std::string(length, 'a'));
    if (offset + length == total)
        message.mutable_packet()->set_encoding(proto::video::ENCODING_VP9);
    return message;
}

//--------------------------------------------------------------------------------------------------
TEST(VideoPacketStreamTest, RejectsInconsistentSizesAndPrematureMetadata)
{
    VideoPacketStream stream;
    auto oversized = fragment(0, kPiece, VideoPacketStream::kMaxFrameSize + 1);
    EXPECT_EQ(stream.append(oversized), Result::INVALID);
    auto empty = fragment(0, 0);
    EXPECT_EQ(stream.append(empty), Result::INVALID);
    auto short_first = fragment(0, kPiece - 1);
    EXPECT_EQ(stream.append(short_first), Result::INVALID);
    auto too_long = fragment(0, kPiece + 1);
    EXPECT_EQ(stream.append(too_long), Result::INVALID);
    auto early_metadata = fragment(0, kPiece);
    early_metadata.mutable_packet()->set_flags(1);
    EXPECT_EQ(stream.append(early_metadata), Result::INVALID);
    auto other_payload = fragment(0, kPiece);
    other_payload.mutable_metrics()->set_quality(12);
    EXPECT_EQ(stream.append(other_payload), Result::INVALID);
    auto duplicate_payload = fragment(0, 1, 1);
    duplicate_payload.mutable_packet()->set_data("data");
    EXPECT_EQ(stream.append(duplicate_payload), Result::INVALID);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoPacketStreamTest, CannotMixFramesOrCompleteAcrossReset)
{
    VideoPacketStream stream;
    auto first = fragment(0, kPiece);
    auto last = fragment(kPiece, 1);
    EXPECT_EQ(stream.append(last), Result::INVALID);
    EXPECT_EQ(stream.append(first), Result::WAITING);
    auto stale = last;
    stale.mutable_fragment()->set_frame_id(41);
    EXPECT_EQ(stream.append(stale), Result::INVALID);
    EXPECT_EQ(stream.append(last), Result::INVALID);
    EXPECT_EQ(stream.append(first), Result::WAITING);
    auto overlap = fragment(kPiece - 1, 2);
    EXPECT_EQ(stream.append(overlap), Result::INVALID);
    EXPECT_EQ(stream.append(first), Result::WAITING);
    auto changed_size = fragment(kPiece, 2, kPiece + 2);
    EXPECT_EQ(stream.append(changed_size), Result::INVALID);
    EXPECT_EQ(stream.append(first), Result::WAITING);
    stream.reset();
    EXPECT_EQ(stream.append(last), Result::INVALID);
    EXPECT_EQ(stream.append(first), Result::WAITING);
    last.clear_packet();
    EXPECT_EQ(stream.append(last), Result::INVALID);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoPacketStreamTest, FreshFrameReplacesIncompleteFrameAndRetainsMetadata)
{
    VideoPacketStream stream;
    auto abandoned = fragment(0, kPiece);
    ASSERT_EQ(stream.append(abandoned), Result::WAITING);
    proto::video::Packet packet;
    packet.set_encoding(proto::video::ENCODING_VP9);
    packet.set_flags(proto::video::PACKET_FLAG_IS_KEY_FRAME);
    packet.mutable_format()->mutable_screen_size()->set_width(1920);
    packet.add_dirty_rect()->set_x(15);
    packet.set_data(std::string(kPiece * 2, 'b'));
    const auto original = packet.SerializeAsString();
    int parts = 0;
    auto receive = [&](Message message)
    {
        EXPECT_LE(message.ByteSizeLong(), VideoPacketStream::kSinglePacketLimit);
        EXPECT_EQ(message.fragment().offset(), kPiece * parts);
        EXPECT_EQ(message.fragment().frame_id(), 0u);
        if (++parts == 1)
        {
            EXPECT_FALSE(message.has_packet());
            ASSERT_EQ(stream.append(message), Result::WAITING);
            return;
        }
        ASSERT_EQ(stream.append(message), Result::COMPLETE);
        EXPECT_TRUE(message.packet().SerializeAsString() == original);
    };
    ASSERT_TRUE(VideoPacketStream::split(packet, 0, receive));
    EXPECT_EQ(parts, 2);
    EXPECT_TRUE(packet.SerializeAsString() == original);
}

} // namespace
