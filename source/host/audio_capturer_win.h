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

#ifndef HOST_AUDIO_CAPTURER_WIN_H
#define HOST_AUDIO_CAPTURER_WIN_H

#include <Audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include "base/time_types.h"
#include "host/audio_capturer.h"
#include "host/win/audio_volume_filter.h"
#include "proto/desktop_audio.h"

class DefaultAudioDeviceChangeDetector;
class QTimer;

// WASAPI loopback capture of the default render endpoint, converted to 48 kHz stereo PCM.
class AudioCapturerWin final : public AudioCapturer
{
    Q_OBJECT

public:
    explicit AudioCapturerWin(QObject* parent = nullptr);
    ~AudioCapturerWin() final;

    // AudioCapturer interface.
    bool start(const PacketCapturedCallback& callback) final;

private:
    // Executes deinitialize() and initialize(). If initialize() function call returns false,
    // deinitialize() will be called again to ensure we will initialize COM components again.
    bool resetAndInitialize();

    // Resets all COM components to nullptr, so isInitialized() will return false.
    void deinitialize();

    // Initializes default audio device related components. These components must be recreated once
    // the default audio device changed. Returns false if initialization failed.
    bool initialize();

    // Whether all components are correctly initialized. If last initialize() function call failed,
    // this function will return false. Otherwise this function will return true.
    bool isInitialized() const;

    // Receives all packets from the audio capture endpoint buffer and pushes them to the network.
    void doCapture();
    void processBuffer(const BYTE* data, UINT32 frames, DWORD flags);

    void onCaptureTimeout();

    PacketCapturedCallback callback_;

    QTimer* capture_timer_ = nullptr;
    MilliSeconds audio_device_period_;
    AudioVolumeFilter volume_filter_;

    Microsoft::WRL::ComPtr<IAudioCaptureClient> audio_capture_client_;
    Microsoft::WRL::ComPtr<IAudioClient> audio_client_;
    Microsoft::WRL::ComPtr<IMMDevice> mm_device_;

    std::unique_ptr<DefaultAudioDeviceChangeDetector> default_device_detector_;

    friend class AudioCapturerWinTest;
    Q_DISABLE_COPY_MOVE(AudioCapturerWin)
};

#endif // HOST_AUDIO_CAPTURER_WIN_H
