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

#include "client/audio_output.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>

namespace {

// Test the same data request used by the audio backends without opening an audio device.
class TestAudioOutput final : public AudioOutput
{
public:
    explicit TestAudioOutput(const NeedMoreDataCB& callback)
        : AudioOutput(callback)
    {
    }

    using AudioOutput::onDataRequest;
    bool start() final { return true; }
    void stop() final {}
};

constexpr size_t kSamplesPer10ms = AudioOutput::kChannels * AudioOutput::kSampleRate / 100;

//--------------------------------------------------------------------------------------------------
TEST(AudioOutputTest, RendersShortAndFractionalDevicePeriods)
{
    qint16 next = 0;
    TestAudioOutput output([&](void* data, size_t bytes)
    {
        auto* samples = static_cast<qint16*>(data);
        for (size_t i = 0; i < bytes / sizeof(qint16); ++i)
            samples[i] = ++next;
        return bytes;
    });

    std::array<qint16, 2 * kSamplesPer10ms> buffer = {};
    const size_t split = kSamplesPer10ms / 2;
    output.onDataRequest(buffer.data(), split);
    output.onDataRequest(buffer.data() + split, buffer.size() - split);

    for (size_t i = 0; i < buffer.size(); ++i)
        EXPECT_EQ(buffer[i], static_cast<qint16>(i + 1));
}

//--------------------------------------------------------------------------------------------------
TEST(AudioOutputTest, RefillsShortReadsAndPadsOnlyTheUnderrun)
{
    size_t remaining = 6;
    TestAudioOutput output([&](void* data, size_t bytes)
    {
        const size_t count = std::min({ bytes / sizeof(qint16), remaining, AudioOutput::kChannels });
        std::fill_n(static_cast<qint16*>(data), count, 42);
        remaining -= count;
        return count * sizeof(qint16);
    });

    std::array<qint16, 12> buffer;
    buffer.fill(-1);
    output.onDataRequest(buffer.data(), buffer.size());

    for (size_t i = 0; i < buffer.size(); ++i)
        EXPECT_EQ(buffer[i], i < 6 ? 42 : 0);
}

//--------------------------------------------------------------------------------------------------
TEST(AudioOutputTest, EmptyRequestDoesNotConsumeSamples)
{
    TestAudioOutput output([](void*, size_t) -> size_t
    {
        ADD_FAILURE() << "Unexpected audio request";
        return 0;
    });
    output.onDataRequest(nullptr, 0);
}

} // namespace
