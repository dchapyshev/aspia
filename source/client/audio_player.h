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

#ifndef CLIENT_AUDIO_PLAYER_H
#define CLIENT_AUDIO_PLAYER_H

#include <QtClassHelperMacros>
#include <QtTypes>

#include <atomic>
#include <memory>
#include <mutex>
#include <queue>

namespace proto::audio {
class Packet;
} // namespace proto::audio

class AudioOutput;

class AudioPlayer
{
public:
    ~AudioPlayer();

    static std::unique_ptr<AudioPlayer> create();
    void addPacket(std::unique_ptr<proto::audio::Packet> packet);
    void setVolume(int percent);

private:
    AudioPlayer();
    bool init();
    size_t onMoreDataRequired(void* data, size_t size);
    void applyVolume(qint16* samples, size_t count);

    std::unique_ptr<AudioOutput> output_;

    std::queue<std::unique_ptr<proto::audio::Packet>> incoming_queue_;
    std::mutex incoming_queue_lock_;

    std::queue<std::unique_ptr<proto::audio::Packet>> work_queue_;
    size_t source_pos_ = 0;

    // Bytes of audio in both queues, which is how far the playback lags behind.
    std::atomic<size_t> queued_bytes_{ 0 };

    std::atomic<float> volume_{ 1.0f };
    float applied_volume_ = 1.0f;

    Q_DISABLE_COPY_MOVE(AudioPlayer)
};

#endif // CLIENT_AUDIO_PLAYER_H
