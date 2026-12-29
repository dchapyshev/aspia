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

#include "host/audio_capturer_win.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

// Run the WASAPI buffer handler and the real silence filter without opening a device.
class AudioCapturerWinTest : public testing::Test
{
protected:
    static constexpr UINT32 kFrames = 480; // 10 ms at 48 kHz.
    static constexpr size_t kBytes = kFrames * 2 * sizeof(qint16);

    void SetUp() override
    {
        capturer_.volume_filter_.initialize(48000, 2);
        capturer_.callback_ = [this](std::unique_ptr<proto::audio::Packet> packet)
        {
            ASSERT_EQ(packet->data_size(), 1);
            packets_.push_back(packet->data(0));
        };
    }

    void capture(const BYTE* data, DWORD flags)
    {
        capturer_.processBuffer(data, kFrames, flags);
    }

    const std::string sound_ = std::string(kBytes, 'A');
    std::vector<std::string> packets_;

private:
    AudioCapturerWin capturer_;
};

//--------------------------------------------------------------------------------------------------
TEST_F(AudioCapturerWinTest, PreservesShortSilenceBetweenAudibleBuffers)
{
    const auto* data = reinterpret_cast<const BYTE*>(sound_.data());
    capture(data, 0);
    capture(data, AUDCLNT_BUFFERFLAGS_SILENT | AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY);
    capture(data, 0);

    ASSERT_EQ(packets_.size(), 3u);
    EXPECT_EQ(packets_[0], sound_);
    EXPECT_EQ(packets_[1], std::string(kBytes, '\0'));
    EXPECT_EQ(packets_[2], sound_);
}

//--------------------------------------------------------------------------------------------------
TEST_F(AudioCapturerWinTest, FiltersLongSilenceWithoutBufferData)
{
    for (int i = 0; i < 100; ++i)
        capture(nullptr, AUDCLNT_BUFFERFLAGS_SILENT);

    ASSERT_EQ(packets_.size(), 100u);
    EXPECT_EQ(packets_.back(), std::string(kBytes, '\0'));

    capture(nullptr, AUDCLNT_BUFFERFLAGS_SILENT);
    EXPECT_EQ(packets_.size(), 100u);

    capture(reinterpret_cast<const BYTE*>(sound_.data()), 0);
    capture(nullptr, AUDCLNT_BUFFERFLAGS_SILENT);
    ASSERT_EQ(packets_.size(), 102u);
    EXPECT_EQ(packets_.back(), std::string(kBytes, '\0'));
}
