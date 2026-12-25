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

#include "host/desktop_agent_client.h"

#include <QThread>

#include "base/numeric_utils.h"
#include "base/power_controller.h"
#include "base/serialization.h"
#include "base/codec/video_quality.h"
#include "common/desktop_session_constants.h"
#include "proto/desktop_audio.h"
#include "proto/desktop_channel.h"
#include "proto/desktop_input.h"
#include "proto/desktop_power.h"
#include "proto/desktop_screen.h"
#include "proto/desktop_video.h"

#if defined(Q_OS_WINDOWS)
#include "base/process_util.h"
#include "host/win/portable_host.h"
#endif // defined(Q_OS_WINDOWS)

namespace {

// Upper bound for a client-supplied preferred screen dimension.
const int kMaxScreenSize = std::numeric_limits<qint16>::max();

} // namespace

//--------------------------------------------------------------------------------------------------
DesktopAgentClient::DesktopAgentClient(QObject* parent)
    : QObject(parent)
{
    CLOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
DesktopAgentClient::~DesktopAgentClient()
{
    CLOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::releaseKeyboardKeys()
{
    proto::input::KeyEvent event;
    event.set_flags(lock_flags_);

    for (quint32 usb_keycode : pressed_keys_)
    {
        event.set_usb_keycode(usb_keycode);
        emit sig_injectKeyEvent(event);
    }

    pressed_keys_.clear();
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::onVideoData(const QByteArray& buffer, bool advanced)
{
    // A new viewer can join while the encoder is still sending frames for the previous group.
    if (!is_video_paused_ && (!advanced || advanced_video_quality_))
        sendSessionMessage(proto::desktop::CHANNEL_ID_VIDEO, buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::onScreenListData(const QByteArray& buffer)
{
    sendSessionMessage(proto::desktop::CHANNEL_ID_SCREEN, buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::onScreenTypeData(const QByteArray& buffer)
{
    sendSessionMessage(proto::desktop::CHANNEL_ID_SCREEN, buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::onCursorPositionData(const QByteArray& buffer)
{
    if (config_.has_value() && config_->cursor_position())
        sendSessionMessage(proto::desktop::CHANNEL_ID_CURSOR, buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::onCursorShapeData(const QByteArray& buffer)
{
    if (config_.has_value() && config_->cursor_shape())
        sendSessionMessage(proto::desktop::CHANNEL_ID_CURSOR, buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::onAudioData(const QByteArray& buffer)
{
    if (is_audio_paused_ || !config_.has_value() || !config_->audio_volume())
        return;

    if (overflow_state_ == proto::desktop::Overflow::STATE_CRITICAL)
        return;

    sendSessionMessage(proto::desktop::CHANNEL_ID_AUDIO, buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::onMessageReceived(quint32 channel_id, const QByteArray& buffer)
{
    quint16 net_channel_id = lowWord(channel_id);
    quint16 ipc_channel_id = highWord(channel_id);

    if (ipc_channel_id == proto::desktop::IPC_CHANNEL_ID_SESSION)
    {
        if (net_channel_id > std::numeric_limits<quint8>::max())
        {
            CLOG(ERROR) << "Too big TCP channel ID number";
            return;
        }

        readSessionMessage(net_channel_id, buffer);
    }
    else if (ipc_channel_id == proto::desktop::IPC_CHANNEL_ID_SERVICE)
    {
        proto::desktop::ServiceToAgentClient message;
        if (!parse(buffer, &message))
        {
            CLOG(ERROR) << "Unable to parse ServiceToDesktop message";
            return;
        }

        if (message.has_overflow())
        {
            readOverflow(message.overflow());
        }
        else if (message.has_bandwidth_change())
        {
            bandwidth_ = message.bandwidth_change().bandwidth();
            CLOG(INFO) << "Bandwidth changed:" << bandwidth_;
            emit sig_bandwidthChanged();
        }
        else
        {
            CLOG(WARNING) << "Unhandled message from service";
        }
    }
    else
    {
        CLOG(WARNING) << "Unhandled message from channel:" << ipc_channel_id;
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readSessionMessage(quint8 channel_id, const QByteArray& buffer)
{
    if (channel_id == proto::desktop::CHANNEL_ID_INPUT)
    {
        proto::input::ClientToHost* message =
            incoming_message_.parse<proto::input::ClientToHost>(buffer);
        if (!message)
        {
            CLOG(ERROR) << "Unable to parse input message";
            return;
        }

        if (message->has_mouse())
            emit sig_injectMouseEvent(message->mouse());
        else if (message->has_touch())
            emit sig_injectTouchEvent(message->touch());
        else if (message->has_key())
            readKeyEvent(message->key());
        else if (message->has_text())
            emit sig_injectTextEvent(message->text());
    }
    else if (channel_id == proto::desktop::CHANNEL_ID_VIDEO)
    {
        proto::video::ClientToHost message;
        if (!parse(buffer, &message))
        {
            CLOG(ERROR) << "Unable to parse video control message";
            return;
        }

        if (message.has_key_frame())
            emit sig_keyFrameRequested();
        else if (message.has_preferred_size())
            readPreferredSize(message.preferred_size());
        else if (message.has_pause())
            readVideoPause(message.pause());
    }
    else if (channel_id == proto::desktop::CHANNEL_ID_SCREEN)
    {
        proto::screen::ClientToHost message;
        if (!parse(buffer, &message))
        {
            CLOG(ERROR) << "Unable to parse screen control message";
            return;
        }

        if (message.has_screen())
            emit sig_selectScreen(message.screen());
    }
    else if (channel_id == proto::desktop::CHANNEL_ID_AUDIO)
    {
        proto::audio::ClientToHost message;
        if (!parse(buffer, &message))
        {
            CLOG(ERROR) << "Unable to parse audio control message";
            return;
        }

        if (message.has_pause())
            readAudioPause(message.pause());
    }
    else if (channel_id == proto::desktop::CHANNEL_ID_POWER)
    {
        proto::power::ClientToHost message;
        if (!parse(buffer, &message))
        {
            CLOG(ERROR) << "Unable to parse power message";
            return;
        }

        if (message.has_power_control())
            readPowerControl(message.power_control());
    }
    else if (channel_id == proto::desktop::CHANNEL_ID_CONTROL)
    {
        proto::control::ClientToHost message;
        if (!parse(buffer, &message))
        {
            CLOG(ERROR) << "Unable to parse control message";
            return;
        }

        if (message.has_capabilities())
            readCapabilities(message.capabilities());
        else if (message.has_config())
            readConfig(message.config());
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::sendSessionMessage(quint8 net_channel_id, const QByteArray& buffer)
{
    quint32 channel_id = makeUint32(proto::desktop::IPC_CHANNEL_ID_SESSION, net_channel_id);
    emit sig_sendMessage(channel_id, buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readKeyEvent(const proto::input::KeyEvent& event)
{
    if (event.flags() & proto::input::KeyEvent::PRESSED)
        pressed_keys_.insert(event.usb_keycode());
    else
        pressed_keys_.erase(event.usb_keycode());

    lock_flags_ = event.flags() & (proto::input::KeyEvent::CAPSLOCK | proto::input::KeyEvent::NUMLOCK);
    emit sig_injectKeyEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readPreferredSize(const proto::video::PreferredSize& size)
{
    if (size.width() < 0 || size.width() > kMaxScreenSize ||
        size.height() < 0 || size.height() > kMaxScreenSize)
    {
        CLOG(ERROR) << "Invalid preferred size:" << size;
        return;
    }

    CLOG(INFO) << "Preferred size changed:" << size;
    preferred_size_.setWidth(size.width());
    preferred_size_.setHeight(size.height());
    emit sig_preferredSizeChanged(preferred_size_);
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readVideoPause(const proto::video::Pause& pause)
{
    is_video_paused_ = pause.enable();
    CLOG(INFO) << "Video paused:" << is_video_paused_;
    if (!is_video_paused_)
        emit sig_keyFrameRequested();
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readAudioPause(const proto::audio::Pause& pause)
{
    is_audio_paused_ = pause.enable();
    CLOG(INFO) << "Audio paused:" << is_audio_paused_;
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readCapabilities(const proto::control::Capabilities& capabilities)
{
    CLOG(INFO) << "Capabilities changed:" << capabilities;

    auto has_flag = [](const proto::control::Capabilities& capabilities, const char* name) -> bool
    {
        for (int i = 0; i < capabilities.flag_size(); ++i)
        {
            const proto::control::Capabilities::Flag& flag = capabilities.flag(i);
            if (flag.name() == name)
                return flag.value();
        }
        return false;
    };

    video_encodings_ = 0;
    if (has_flag(capabilities, kFlagVideoVP9))
        video_encodings_ |= proto::video::ENCODING_VP9;
    if (has_flag(capabilities, kFlagVideoAV1))
        video_encodings_ |= proto::video::ENCODING_AV1;

    advanced_video_quality_ = has_flag(capabilities, kFlagAdvancedVideoQuality) &&
                              has_flag(capabilities, kFlagVideoVP9);
    if (config_)
        config_->set_quality(VideoQuality::negotiated(config_->quality(), advanced_video_quality_));

    opus_supported_ = has_flag(capabilities, kFlagAudioOpus);
    file_clipboard_supported_ = has_flag(capabilities, kFlagFileClipboard);

    sendCapabilities();

    // If the client has already been configured and is now revoking a capability, the agent must
    // re-evaluate which codec to use.
    if (config_.has_value())
        emit sig_configured();
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readConfig(const proto::control::Config& config)
{
    config_ = config;
    config_->set_quality(VideoQuality::negotiated(config.quality(), advanced_video_quality_));
    if (VideoQuality::usesNativeSize(config_->quality()) && advanced_video_quality_)
        config_->set_disable_preferred_size(true);
    CLOG(INFO) << "Config changed:" << *config_;

    if (config_->disable_preferred_size() && !preferred_size_.isEmpty())
    {
        preferred_size_ = QSize();
        emit sig_preferredSizeChanged(preferred_size_);
    }

    // The client sends the initial preferred size in the config only when the session opens in a
    // tab. Apply it once, before the first resize event arrives. Later PreferredSize messages
    // (window resize) take over, so an already known size must not be overwritten.
    if (!config_->disable_preferred_size() && preferred_size_.isEmpty() && config.has_preferred_size() &&
        config.preferred_size().width() > 0 && config.preferred_size().width() <= kMaxScreenSize &&
        config.preferred_size().height() > 0 && config.preferred_size().height() <= kMaxScreenSize)
    {
        preferred_size_.setWidth(config.preferred_size().width());
        preferred_size_.setHeight(config.preferred_size().height());
        emit sig_preferredSizeChanged(preferred_size_);
    }

    emit sig_configured();
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readPowerControl(const proto::power::Control& control)
{
    CLOG(INFO) << "Received:" << control;
    switch (control.action())
    {
        case proto::power::Control::ACTION_LOGOFF:
            PowerController::logoff();
            break;

        case proto::power::Control::ACTION_LOCK:
            PowerController::lock();
            break;

        default:
            CLOG(ERROR) << "Unhandled power control action:" << control.action();
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::readOverflow(const proto::desktop::Overflow& overflow)
{
    if (overflow.state() != overflow_state_)
    {
        CLOG(INFO) << "Overflow state changed from" << overflow_state_ << "to" << overflow.state();
        overflow_state_ = overflow.state();
    }

    backlog_bytes_ = overflow.backlog_bytes();
    emit sig_backlogChanged();
}

//--------------------------------------------------------------------------------------------------
void DesktopAgentClient::sendCapabilities()
{
    // Create a capabilities.
    proto::control::HostToClient message;
    proto::control::Capabilities* capabilities = message.mutable_capabilities();

    auto add_flag = [capabilities](const char* name, bool value)
    {
        proto::control::Capabilities::Flag* flag = capabilities->add_flag();
        flag->set_name(name);
        flag->set_value(value);
    };

    bool portable = false;
    bool elevated = false;

#if defined(Q_OS_WINDOWS)
    portable = PortableHost::isActive();
    elevated = ProcessUtil::isProcessElevated();
#endif // defined(Q_OS_WINDOWS)

    // Capabilities implemented by the agent on every platform.
    add_flag(kFlagAdvancedVideoQuality, advanced_video_quality_);
    add_flag(kFlagClipboard, true);
    add_flag(kFlagCursorPosition, true);
    add_flag(kFlagCursorShape, true);
    add_flag(kFlagPasteAsKeystrokes, true);
    add_flag(kFlagLockAtDisconnect, !portable || elevated);
    add_flag(kFlagPowerControl, !portable || elevated);
    add_flag(kFlagSelectScreen, true);
    add_flag(kFlagTaskManager, !portable || elevated);

#if defined(Q_OS_WINDOWS)
    add_flag(kFlagOSWindows, true);
    add_flag(kFlagBlockInput, !portable);
    add_flag(kFlagDesktopEffects, true);
    add_flag(kFlagDesktopWallpaper, true);
    add_flag(kFlagFileClipboard, true);
    add_flag(kFlagPortable, portable);
    add_flag(kFlagElevated, elevated);
#elif defined(Q_OS_LINUX)
    add_flag(kFlagOSLinux, true);
    add_flag(kFlagDesktopWallpaper, true);
#elif defined(Q_OS_MACOS)
    add_flag(kFlagOSMacOS, true);
    add_flag(kFlagFileClipboard, true);
#else
#warning Not implemented
#endif

    CLOG(INFO) << "Sending:" << *capabilities;
    sendSessionMessage(proto::desktop::CHANNEL_ID_CONTROL, serialize(message));
}
