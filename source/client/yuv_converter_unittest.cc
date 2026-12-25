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

#include "client/yuv_converter.h"

#include "base/codec/video_encoder.h"
#include "base/codec/video_packet_stream.h"
#include "base/codec/video_quality.h"
#include "base/codec/webm_video_encoder.h"
#include "base/desktop/frame_aligned.h"
#include "proto/desktop_video.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

using Format = VideoDecoder::YuvView::Format;

//--------------------------------------------------------------------------------------------------
TEST(YuvConverterTest, FullColorPreservesSinglePixelTextAcrossProfileChanges)
{
    // Repeated 5x7 A's, alternating red and green on blue. The strokes are only a pixel
    // wide, so any 4:2:0 conversion in this path would bleed color into the background.
    constexpr int glyph[] = { 14, 17, 17, 31, 17, 17, 17 };
    const QSize size(65, 49);
    auto frame = FrameAligned::create(size, 32);
    ASSERT_TRUE(frame);
    *frame->updatedRegion() += QRect(QPoint(), size);
    for (int y = 0; y < size.height(); ++y)
    {
        for (int x = 0; x < size.width(); ++x)
        {
            quint8* pixel = frame->frameDataAtPos(x, y);
            const bool stroke = y % 8 < 7 && (glyph[y % 8] & (1 << (x % 6)));
            pixel[0] = stroke ? 0 : 255;
            pixel[1] = stroke && x % 12 < 6 ? 255 : 0;
            pixel[2] = stroke && x % 12 >= 6 ? 255 : 0;
            pixel[3] = 255;
        }
    }

    auto encoder = VideoEncoder::create(proto::video::ENCODING_VP9);
    auto decoder = VideoDecoder::create(proto::video::ENCODING_VP9);
    ASSERT_TRUE(encoder);
    ASSERT_TRUE(decoder);
    YuvConverter converter;
    for (quint32 quality : { VideoQuality::kHigh, VideoQuality::kNative,
                             VideoQuality::kLossless, VideoQuality::kHigh })
    {
        SCOPED_TRACE(quality);
        encoder->setQuality(quality);
        proto::video::Packet packet;
        ASSERT_EQ(encoder->encode(frame.get(), &packet), VideoEncoder::Result::SUCCESS);
        ASSERT_EQ(decoder->decode(packet), VideoDecoder::Result::SUCCESS);
        const auto& decoded = decoder->frame();
        ASSERT_EQ(decoded.format(), quality == VideoQuality::kHigh ? Format::I420 : Format::GBR444);

        QList<QRect> dirty;
        for (const auto& rect : packet.dirty_rect())
            dirty.append(QRect(rect.x(), rect.y(), rect.width(), rect.height()));
        ASSERT_FALSE(dirty.isEmpty());
        ASSERT_NE(converter.convert(decoded, dirty), YuvConverter::Result::FAILED);

        const auto output = converter.frame().read();
        int max_error = 0;
        for (int y = 0; y < size.height(); ++y)
        {
            const quint8* actual = output.get().frameDataAtPos(0, y);
            const quint8* expected = frame->frameDataAtPos(0, y);
            for (int i = 0; i < size.width() * 4; ++i)
                max_error = std::max(max_error, std::abs(actual[i] - expected[i]));
        }

        if (quality == VideoQuality::kLossless)
            EXPECT_EQ(max_error, 0);
        else if (quality == VideoQuality::kNative)
            EXPECT_LT(max_error, 32);
        else
            EXPECT_GT(max_error, 32);
    }
}

//--------------------------------------------------------------------------------------------------
TEST(YuvConverterTest, Lossless1080pSurvivesFragmentationAndProtobufRoundTrip)
{
    // A deterministic noisy desktop exceeds the per-message limit even at 1080p.
    constexpr size_t kMessageLimit = 5 * 1024 * 1024;
    const QSize size(1920, 1080);
    auto frame = FrameAligned::create(size, 32);
    ASSERT_TRUE(frame);
    *frame->updatedRegion() += QRect(QPoint(), size);
    quint32 seed = 1;
    for (int y = 0; y < size.height(); ++y)
    {
        quint8* row = frame->frameDataAtPos(0, y);
        for (int x = 0; x < size.width(); ++x)
        {
            seed = seed * 1664525u + 1013904223u;
            row[4 * x] = static_cast<quint8>(seed >> 24);
            row[4 * x + 1] = static_cast<quint8>(seed >> 16);
            row[4 * x + 2] = static_cast<quint8>(seed >> 8);
            row[4 * x + 3] = 255;
        }
    }

    auto encoder = VideoEncoder::create(proto::video::ENCODING_VP9);
    ASSERT_TRUE(encoder);
    encoder->setQuality(VideoQuality::kLossless);
    proto::video::Packet packet;
    ASSERT_EQ(encoder->encode(frame.get(), &packet), VideoEncoder::Result::SUCCESS);
    ASSERT_GT(packet.data().size(), kMessageLimit);

    VideoPacketStream stream;
    proto::video::Packet received;
    size_t fragments = 0;
    const auto send = [&](const proto::video::HostToClient& message)
    {
        std::string wire;
        ASSERT_TRUE(message.SerializeToString(&wire));
        ASSERT_LE(wire.size(), kMessageLimit);
        proto::video::HostToClient incoming;
        ASSERT_TRUE(incoming.ParseFromString(wire));
        ASSERT_TRUE(incoming.has_fragment());
        ASSERT_LE(incoming.fragment().data().size(), VideoPacketStream::kPieceSize);
        ++fragments;

        const auto result = stream.append(incoming);
        if (result == VideoPacketStream::Result::COMPLETE)
            received.Swap(incoming.mutable_packet());
        else
            ASSERT_EQ(result, VideoPacketStream::Result::WAITING);
    };
    ASSERT_TRUE(VideoPacketStream::split(packet, 1, send));
    ASSERT_GT(fragments, 1u);
    ASSERT_EQ(received.data().size(), packet.data().size());

    auto decoder = VideoDecoder::create(received.encoding());
    ASSERT_TRUE(decoder);
    ASSERT_EQ(decoder->decode(received), VideoDecoder::Result::SUCCESS);
    ASSERT_EQ(decoder->frame().format(), Format::GBR444);
    ASSERT_EQ(decoder->frame().size(), size);
    QList<QRect> dirty;
    for (const auto& rect : received.dirty_rect())
        dirty.append(QRect(rect.x(), rect.y(), rect.width(), rect.height()));
    YuvConverter converter;
    ASSERT_EQ(converter.convert(decoder->frame(), dirty), YuvConverter::Result::NEW_FRAME);
    const auto output = converter.frame().read();
    for (int y = 0; y < size.height(); ++y)
    {
        ASSERT_EQ(std::memcmp(frame->frameDataAtPos(0, y), output.get().frameDataAtPos(0, y),
                              static_cast<size_t>(size.width()) * 4), 0) << "Row " << y;
    }
}

//--------------------------------------------------------------------------------------------------
TEST(YuvConverterTest, FullColorClipsOddDirtyRectangleAndPreservesTheOtherPixels)
{
    quint8 g[5 * 3] = {};
    quint8 b[6 * 3] = {};
    quint8 r[7 * 3] = {};
    VideoDecoder::YuvView view;
    view.reset(QSize(5, 3), Format::GBR444);
    view.setPlane(0, g, 5);
    view.setPlane(1, b, 6);
    view.setPlane(2, r, 7);
    YuvConverter converter;
    ASSERT_EQ(converter.convert(view, { QRect(0, 0, 5, 3) }), YuvConverter::Result::NEW_FRAME);

    for (int i = 0; i < 15; ++i)
    {
        g[i] = static_cast<quint8>(i + 10);
        b[(i / 5) * 6 + i % 5] = static_cast<quint8>(i + 20);
        r[(i / 5) * 7 + i % 5] = static_cast<quint8>(i + 30);
    }
    ASSERT_EQ(converter.convert(view, { QRect(1, 1, 6, 4) }), YuvConverter::Result::LAST_FRAME);
    const auto output = converter.frame().read();
    for (int y = 0; y < 3; ++y)
    {
        for (int x = 0; x < 5; ++x)
        {
            const quint8* pixel = output.get().frameDataAtPos(x, y);
            const bool dirty = x >= 1 && y >= 1;
            EXPECT_EQ(pixel[0], dirty ? b[y * 6 + x] : 0);
            EXPECT_EQ(pixel[1], dirty ? g[y * 5 + x] : 0);
            EXPECT_EQ(pixel[2], dirty ? r[y * 7 + x] : 0);
            EXPECT_EQ(pixel[3], 255);
        }
    }
}

//--------------------------------------------------------------------------------------------------
TEST(YuvConverterTest, SubsampledOddDirtyRectangleMatchesFullFrame)
{
    quint8 y[15];
    std::memset(y, 120, sizeof(y));
    const quint8 u[] = { 32, 96, 160, 224, 128, 64 };
    const quint8 v[] = { 192, 48, 120, 32, 208, 144 };
    VideoDecoder::YuvView view;
    view.reset(QSize(5, 3));
    view.setPlane(0, y, 5);
    view.setPlane(1, u, 3);
    view.setPlane(2, v, 3);

    YuvConverter full;
    YuvConverter partial;
    ASSERT_EQ(full.convert(view, { QRect(0, 0, 5, 3) }), YuvConverter::Result::NEW_FRAME);
    ASSERT_EQ(partial.convert(view, { QRect(1, 1, 4, 2) }), YuvConverter::Result::NEW_FRAME);
    const auto expected = full.frame().read();
    const auto actual = partial.frame().read();
    for (int row = 1; row < 3; ++row)
    {
        EXPECT_EQ(std::memcmp(actual.get().frameDataAtPos(1, row),
                              expected.get().frameDataAtPos(1, row), 4 * 4), 0);
    }
}

//--------------------------------------------------------------------------------------------------
TEST(YuvConverterTest, InvalidPlanesAreNotDisplayedOrRecorded)
{
    quint8 data[16] = {};
    VideoDecoder::YuvView view;
    view.reset(QSize(4, 4), Format::GBR444);
    view.setPlane(0, data, 4);
    view.setPlane(1, data, 4);
    YuvConverter converter;
    WebmVideoEncoder recorder;
    proto::video::Packet packet;
    for (int stride : { 0, 2 })
    {
        if (stride)
            view.setPlane(2, data, stride);
        EXPECT_FALSE(view.isValid());
        EXPECT_EQ(converter.convert(view, { QRect(0, 0, 4, 4) }), YuvConverter::Result::FAILED);
        EXPECT_FALSE(recorder.encode(view, &packet));
    }
}

//--------------------------------------------------------------------------------------------------
TEST(YuvConverterTest, RecordingConvertsFullColorToI420AcrossProfileChanges)
{
    const QSize size(65, 49);
    constexpr int stride = 80;
    quint8 plane0[stride * 64];
    quint8 plane1[stride * 64];
    quint8 plane2[stride * 64];
    WebmVideoEncoder recorder;
    auto decoder = VideoDecoder::create(proto::video::ENCODING_VP9);
    ASSERT_TRUE(decoder);

    for (Format format : { Format::GBR444, Format::I420, Format::GBR444 })
    {
        // Alternate full-range red with limited-range black. Exercise both the reusable
        // conversion buffer and the zero-copy I420 path without changing dimensions.
        const bool red = format == Format::GBR444;
        std::memset(plane0, red ? 0 : 16, sizeof(plane0));
        std::memset(plane1, red ? 0 : 128, sizeof(plane1));
        std::memset(plane2, red ? 255 : 128, sizeof(plane2));
        VideoDecoder::YuvView view;
        view.reset(size, format);
        view.setPlane(0, plane0, stride);
        view.setPlane(1, plane1, stride);
        view.setPlane(2, plane2, stride);

        proto::video::Packet packet;
        ASSERT_TRUE(recorder.encode(view, &packet));
        ASSERT_EQ(decoder->decode(packet), VideoDecoder::Result::SUCCESS);
        const auto& decoded = decoder->frame();
        ASSERT_EQ(decoded.format(), Format::I420);
        ASSERT_EQ(decoded.size(), size);
        for (QPoint pos : { QPoint(0, 0), QPoint(32, 24), QPoint(64, 48) })
        {
            EXPECT_NEAR(*decoded.planeDataAt(0, pos.x(), pos.y()), red ? 82 : 16, 6);
            EXPECT_NEAR(*decoded.planeDataAt(1, pos.x(), pos.y()), red ? 90 : 128, 6);
            EXPECT_NEAR(*decoded.planeDataAt(2, pos.x(), pos.y()), red ? 240 : 128, 6);
        }
    }
}

} // namespace
