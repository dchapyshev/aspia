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

#include <QTimer>

#include "base/logging.h"
#include "host/win/default_audio_device_change_detector.h"

#include <algorithm>
#include <utility>

#include <comdef.h>
#include <avrt.h>
#include <mmreg.h>
#include <mmsystem.h>
#include <objbase.h>
#include <qt_windows.h>

namespace {

const int kBytesPerSample = 2;
const int kBitsPerSample = kBytesPerSample * 8;
const auto kChannels = proto::audio::Packet::CHANNELS_STEREO;
const auto kSamplingRate = proto::audio::Packet::SAMPLING_RATE_48000;
const MilliSeconds kRetryInterval { 5000 };

// Conversion factor from 100ns to 1ms.
const int k100nsPerMillisecond = 10000;

// Tolerance for catching packets of silence. If all samples have absolute
// value less than this threshold, the packet will be counted as a packet of
// silence. A value of 2 was chosen, because Windows can give samples of 1 and
// -1, even when no audio is playing.
const int kSilenceThreshold = 2;

// Lower bound for timer intervals, in milliseconds.
const MilliSeconds kMinTimerInterval { 30 };

// Upper bound for the timer precision error, in milliseconds.
// Timers are supposed to be accurate to 20ms, so we use 30ms to be safe.
const int kMaxExpectedTimerLag = 30;

}  // namespace

//--------------------------------------------------------------------------------------------------
AudioCapturerWin::AudioCapturerWin(QObject* parent)
    : AudioCapturer(parent),
      capture_timer_(new QTimer(this)),
      volume_filter_(kSilenceThreshold)
{
    LOG(INFO) << "Ctor";

    connect(capture_timer_, &QTimer::timeout, this, &AudioCapturerWin::onCaptureTimeout);
}

//--------------------------------------------------------------------------------------------------
AudioCapturerWin::~AudioCapturerWin()
{
    LOG(INFO) << "Dtor";
    deinitialize();
}

//--------------------------------------------------------------------------------------------------
bool AudioCapturerWin::start(const PacketCapturedCallback& callback)
{
    LOG(INFO) << "Starting audio capturer";
    callback_ = callback;

    // A display or headset may be the only output device and still be disconnected at login.
    // Keep the timer alive so that plugging it in does not require a new desktop session.
    onCaptureTimeout();
    return capture_timer_->isActive();
}

//--------------------------------------------------------------------------------------------------
bool AudioCapturerWin::resetAndInitialize()
{
    deinitialize();
    if (!initialize())
    {
        LOG(ERROR) << "initialize failed";
        deinitialize();
        return false;
    }
    return true;
}

//--------------------------------------------------------------------------------------------------
void AudioCapturerWin::deinitialize()
{
    LOG(INFO) << "Deinitialize audio capturer";

    default_device_detector_.reset();
    audio_capture_client_.Reset();
    if (audio_client_)
        audio_client_->Stop();
    audio_client_.Reset();
    mm_device_.Reset();
}

//--------------------------------------------------------------------------------------------------
bool AudioCapturerWin::initialize()
{
    LOG(INFO) << "Audio capturer initializing";
    DCHECK(!audio_capture_client_.Get());
    DCHECK(!audio_client_.Get());
    DCHECK(!mm_device_.Get());

    _com_error hr = S_OK;
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> mm_device_enumerator;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          IID_PPV_ARGS(&mm_device_enumerator));
    if (FAILED(hr.Error()))
    {
        LOG(ERROR) << "Failed to create IMMDeviceEnumerator:" << hr;
        return false;
    }

    default_device_detector_.reset(new DefaultAudioDeviceChangeDetector(mm_device_enumerator));

    // Get the audio endpoint.
    hr = mm_device_enumerator->GetDefaultAudioEndpoint(eRender, eConsole, mm_device_.GetAddressOf());
    if (FAILED(hr.Error()))
    {
        LOG(ERROR) << "Failed to get IMMDevice:" << hr;
        return false;
    }

    // Get an audio client.
    hr = mm_device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &audio_client_);
    if (FAILED(hr.Error()))
    {
        LOG(ERROR) << "Failed to get an IAudioClient:" << hr;
        return false;
    }

    REFERENCE_TIME device_period;
    hr = audio_client_->GetDevicePeriod(&device_period, nullptr);
    if (FAILED(hr.Error()))
    {
        LOG(ERROR) << "IAudioClient::GetDevicePeriod failed:" << hr;
        return false;
    }

    // We round up, if |device_period| / |k100nsPerMillisecond| is not a whole number.
    MilliSeconds device_period_in_milliseconds(1 + ((device_period - 1) / k100nsPerMillisecond));

    audio_device_period_ = std::max(device_period_in_milliseconds, kMinTimerInterval);

    // Request the encoder's native format. Using the device channel count directly would
    // hand 5.1 or 7.1 packets to an Opus encoder which only accepts mono or stereo.
    WAVEFORMATEX format = {};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = kChannels;
    format.nSamplesPerSec = kSamplingRate;
    format.wBitsPerSample = kBitsPerSample;
    format.nBlockAlign = kChannels * kBytesPerSample;
    format.nAvgBytesPerSec = kSamplingRate * format.nBlockAlign;

    const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    hr = audio_client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags,
        (kMaxExpectedTimerLag + audio_device_period_.count()) * k100nsPerMillisecond,
        0, &format, nullptr);
    if (FAILED(hr.Error()))
    {
        LOG(ERROR) << "Failed to initialize IAudioClient:" << hr;
        return false;
    }

    // Get an IAudioCaptureClient.
    hr = audio_client_->GetService(IID_PPV_ARGS(&audio_capture_client_));
    if (FAILED(hr.Error()))
    {
        LOG(ERROR) << "Failed to get an IAudioCaptureClient:" << hr;
        return false;
    }

    // Start the IAudioClient.
    hr = audio_client_->Start();
    if (FAILED(hr.Error()))
    {
        LOG(ERROR) << "Failed to start IAudioClient:" << hr;
        return false;
    }

    volume_filter_.activateBy(mm_device_.Get());
    volume_filter_.initialize(kSamplingRate, kChannels);

    LOG(INFO) << "Audio capturer initialized";
    return true;
}

//--------------------------------------------------------------------------------------------------
bool AudioCapturerWin::isInitialized() const
{
    // All Com components should be initialized / deinitialized together.
    return !!audio_client_;
}

//--------------------------------------------------------------------------------------------------
void AudioCapturerWin::doCapture()
{
    if (!isInitialized() || default_device_detector_->getAndReset())
    {
        if (!resetAndInitialize())
        {
            // Initialization failed, we should wait for next doCapture call.
            return;
        }
    }

    // Fetch all packets from the audio capture endpoint buffer.
    _com_error hr = S_OK;
    while (true)
    {
        UINT32 next_packet_size;
        hr = audio_capture_client_->GetNextPacketSize(&next_packet_size);
        if (FAILED(hr.Error()))
            break;

        if (next_packet_size <= 0)
            return;

        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        hr = audio_capture_client_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
        if (FAILED(hr.Error()))
            break;
        if (hr.Error() == AUDCLNT_S_BUFFER_EMPTY)
            return;

        processBuffer(data, frames, flags);

        hr = audio_capture_client_->ReleaseBuffer(frames);
        if (FAILED(hr.Error()))
            break;
    }

    // Reopen the default endpoint even if no device-change notification arrived.
    if (hr.Error() != AUDCLNT_E_DEVICE_INVALIDATED)
        LOG(ERROR) << "Failed to capture an audio packet:" << hr;
    deinitialize();
}

//--------------------------------------------------------------------------------------------------
void AudioCapturerWin::processBuffer(const BYTE* data, UINT32 frames, DWORD flags)
{
    const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
    if (!frames || (!silent && !data))
        return;

    // A silent packet still occupies time. Ignore its data and let the silence detector
    // decide when to stop forwarding a long pause.
    const size_t bytes = static_cast<size_t>(frames) * kChannels * kBytesPerSample;
    auto packet = std::make_unique<proto::audio::Packet>();
    if (silent)
        packet->add_data()->resize(bytes, '\0');
    else
        packet->add_data(data, bytes);

    // Apply the host volume to our own copy, leaving the WASAPI buffer untouched.
    auto* samples = reinterpret_cast<qint16*>(packet->mutable_data(0)->data());
    if (!volume_filter_.apply(samples, frames))
        return;

    packet->set_encoding(proto::audio::ENCODING_RAW);
    packet->set_sampling_rate(kSamplingRate);
    packet->set_bytes_per_sample(proto::audio::Packet::BYTES_PER_SAMPLE_2);
    packet->set_channels(kChannels);
    callback_(std::move(packet));
}

//--------------------------------------------------------------------------------------------------
void AudioCapturerWin::onCaptureTimeout()
{
    doCapture();
    capture_timer_->start(isInitialized() ? audio_device_period_ : kRetryInterval);
}

//--------------------------------------------------------------------------------------------------
bool AudioCapturer::isSupported()
{
    return true;
}
