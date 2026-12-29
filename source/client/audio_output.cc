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

#include "base/logging.h"

#if defined(Q_OS_WINDOWS)
#include "client/audio_output_win.h"
#elif defined(Q_OS_MACOS)
#include "client/audio_output_mac.h"
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include "client/audio_output_pulse.h"
#elif defined(Q_OS_ANDROID)
#include "client/audio_output_android.h"
#endif

#include <algorithm>
#include <cstring>

//--------------------------------------------------------------------------------------------------
AudioOutput::AudioOutput(const NeedMoreDataCB& need_more_data_cb)
    : need_more_data_cb_(need_more_data_cb)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
// static
std::unique_ptr<AudioOutput> AudioOutput::create(const NeedMoreDataCB& need_more_data_cb)
{
#if defined(Q_OS_WINDOWS)
    return std::make_unique<AudioOutputWin>(need_more_data_cb);
#elif defined(Q_OS_MACOS)
    return std::make_unique<AudioOutputMac>(need_more_data_cb);
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    return std::make_unique<AudioOutputPulse>(need_more_data_cb);
#elif defined(Q_OS_ANDROID)
    return std::make_unique<AudioOutputAndroid>(need_more_data_cb);
#else
    NOTIMPLEMENTED();
    return nullptr;
#endif
}

//--------------------------------------------------------------------------------------------------
void AudioOutput::onDataRequest(qint16* audio_samples, size_t audio_samples_count)
{
    static const size_t kSamplesPerChannel10ms = kSampleRate * 10 / 1000;
    static const size_t kSamplesPer10ms = kChannels * kSamplesPerChannel10ms;
    static const size_t kBytesPer10ms = kSamplesPer10ms * sizeof(qint16);

    // WASAPI can request less than 10 ms or a fractional number of 10 ms chunks. Feed the
    // entire buffer, including its tail. The player can also return a short read at a queue
    // boundary even if the next packet is already available.
    auto* data = reinterpret_cast<quint8*>(audio_samples);
    size_t remaining = audio_samples_count * sizeof(qint16);
    while (remaining)
    {
        const size_t num_bytes = need_more_data_cb_(data, std::min(remaining, kBytesPer10ms));
        if (!num_bytes)
        {
            memset(data, 0, remaining);
            return;
        }

        data += num_bytes;
        remaining -= num_bytes;
    }
}
