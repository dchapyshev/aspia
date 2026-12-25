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

#ifndef HOST_DESKTOP_AGENT_CLIENT_H
#define HOST_DESKTOP_AGENT_CLIENT_H

#include <QObject>

#include <optional>
#include <unordered_set>

#include "base/logging.h"
#include "base/serialization.h"
#include "proto/desktop_control.h"
#include "proto/desktop_input.h"
#include "proto/desktop_internal.h"

namespace proto::audio {
class Pause;
} // namespace proto::audio

namespace proto::power {
class Control;
} // namespace proto::power

namespace proto::screen {
class Screen;
} // namespace proto::screen

namespace proto::video {
class Pause;
class PreferredSize;
} // namespace proto::video

class DesktopAgentClient final : public QObject
{
    Q_OBJECT

public:
    explicit DesktopAgentClient(QObject* parent = nullptr);
    ~DesktopAgentClient() final;

    proto::desktop::Overflow::State overflowState() const { return overflow_state_; }
    const QSize& preferredSize() const { return preferred_size_; }
    qint64 bandwidth() const { return bandwidth_; }
    qint64 backlog() const { return backlog_bytes_; }
    std::optional<proto::control::Config> config() const { return config_; }

    quint32 videoEncodings() const { return video_encodings_; }
    bool isFileClipboardSupported() const { return file_clipboard_supported_; }

    quint32 requestedAudioVolume() const
    {
        return opus_supported_ && config_ ? config_->audio_volume() : 0;
    }

    void releaseKeyboardKeys();

    void onVideoData(const QByteArray& buffer);
    void onScreenListData(const QByteArray& buffer);
    void onScreenTypeData(const QByteArray& buffer);
    void onCursorPositionData(const QByteArray& buffer);
    void onCursorShapeData(const QByteArray& buffer);
    void onAudioData(const QByteArray& buffer);

public slots:
    void onMessageReceived(quint32 channel_id, const QByteArray& buffer);

signals:
    void sig_sendMessage(quint32 channel_id, const QByteArray& buffer);
    void sig_injectKeyEvent(const proto::input::KeyEvent& event);
    void sig_injectTextEvent(const proto::input::TextEvent& event);
    void sig_injectMouseEvent(const proto::input::MouseEvent& event);
    void sig_injectTouchEvent(const proto::input::TouchEvent& event);
    void sig_selectScreen(const proto::screen::Screen& screen);
    void sig_preferredSizeChanged(const QSize& size);
    void sig_keyFrameRequested();
    void sig_bandwidthChanged();
    void sig_backlogChanged();
    void sig_configured();
    void sig_finished();

private:
    void readSessionMessage(quint8 channel_id, const QByteArray& buffer);
    void sendSessionMessage(quint8 channel_id, const QByteArray& buffer);

    void readKeyEvent(const proto::input::KeyEvent& event);
    void readPreferredSize(const proto::video::PreferredSize& size);
    void readVideoPause(const proto::video::Pause& pause);
    void readAudioPause(const proto::audio::Pause& pause);
    void readCapabilities(const proto::control::Capabilities& capabilities);
    void readConfig(const proto::control::Config& config);
    void readPowerControl(const proto::power::Control& control);
    void readOverflow(const proto::desktop::Overflow& overflow);
    void sendCapabilities();

    proto::desktop::Overflow::State overflow_state_ = proto::desktop::Overflow::STATE_NONE;
    std::optional<proto::control::Config> config_;

    quint32 video_encodings_ = 0;
    bool opus_supported_ = false;
    bool file_clipboard_supported_ = false;

    QSize preferred_size_;
    qint64 bandwidth_ = 0;
    qint64 backlog_bytes_ = 0;

    bool is_video_paused_ = false;
    bool is_audio_paused_ = false;

    std::unordered_set<quint32> pressed_keys_;
    quint32 lock_flags_ = 0;

    Parser<proto::input::ClientToHost> incoming_message_;

    LOG_DECLARE_CONTEXT(DesktopAgentClient);
    Q_DISABLE_COPY_MOVE(DesktopAgentClient)
};

#endif // HOST_DESKTOP_AGENT_CLIENT_H
