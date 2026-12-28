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

#include "client/webm_file_writer.h"

#include "base/codec/video_encoder_aom.h"
#include "base/codec/video_quality.h"
#include "base/desktop/frame_aligned.h"
#include "proto/desktop_video.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QRect>
#include <QSize>
#include <QTemporaryDir>

#include <cstring>
#include <memory>

namespace {

const QSize kFrameSize(64, 48);

//--------------------------------------------------------------------------------------------------
proto::video::Packet encodeFrame(VideoEncoder* encoder, const QSize& size, int pixels_value)
{
    std::unique_ptr<Frame> frame = FrameAligned::create(size, 32);
    memset(frame->frameData(), pixels_value,
           static_cast<size_t>(frame->stride()) * static_cast<size_t>(size.height()));
    *frame->updatedRegion() += QRect(QPoint(0, 0), size);

    proto::video::Packet packet;
    EXPECT_EQ(encoder->encode(frame.get(), &packet), VideoEncoder::Result::SUCCESS);
    return packet;
}

//--------------------------------------------------------------------------------------------------
class WebmFileWriterTest : public testing::Test
{
protected:
    qsizetype fileCount() const { return QDir(directory_.path()).entryList({ "*.webm" }, QDir::Files).size(); }

    QTemporaryDir directory_;
    WebmFileWriter writer_{ directory_.path(), "test" };
    VideoEncoderAom encoder_;
};

} // namespace

//--------------------------------------------------------------------------------------------------
TEST_F(WebmFileWriterTest, KeyFrameOfTheSameSizeStaysInTheFile)
{
    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0x40), kFrameSize);
    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0x80), kFrameSize);

    encoder_.setKeyFrameRequired(true);
    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0xC0), kFrameSize);

    EXPECT_EQ(writer_.lastError(), WebmFileWriter::Error::NONE);
    EXPECT_EQ(fileCount(), 1);
}

//--------------------------------------------------------------------------------------------------
TEST_F(WebmFileWriterTest, NewFrameSizeStartsANewFile)
{
    const QSize kNewFrameSize(128, 96);

    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0x40), kFrameSize);
    writer_.addVideoPacket(encodeFrame(&encoder_, kNewFrameSize, 0x80), kNewFrameSize);

    EXPECT_EQ(writer_.lastError(), WebmFileWriter::Error::NONE);
    EXPECT_EQ(fileCount(), 2);
}

//--------------------------------------------------------------------------------------------------
TEST_F(WebmFileWriterTest, SwitchingToLosslessAndBackStartsNewFiles)
{
    auto vp9 = VideoEncoder::create(proto::video::ENCODING_VP9);
    ASSERT_TRUE(vp9);
    vp9->setQuality(VideoQuality::kLossless);

    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0x40), kFrameSize);
    writer_.addVideoPacket(encodeFrame(vp9.get(), kFrameSize, 0x80), kFrameSize);
    encoder_.setKeyFrameRequired(true);
    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0xC0), kFrameSize);

    EXPECT_EQ(writer_.lastError(), WebmFileWriter::Error::NONE);
    EXPECT_EQ(fileCount(), 3);
}

//--------------------------------------------------------------------------------------------------
TEST_F(WebmFileWriterTest, FileStartsWithAKeyFrame)
{
    encodeFrame(&encoder_, kFrameSize, 0x40);
    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0x80), kFrameSize);
    EXPECT_EQ(fileCount(), 0);

    encoder_.setKeyFrameRequired(true);
    writer_.addVideoPacket(encodeFrame(&encoder_, kFrameSize, 0xC0), kFrameSize);
    EXPECT_EQ(writer_.lastError(), WebmFileWriter::Error::NONE);
    EXPECT_EQ(fileCount(), 1);
}
