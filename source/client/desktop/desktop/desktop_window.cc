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

#include "client/desktop/desktop/desktop_window.h"

#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QHBoxLayout>
#include <QPalette>
#include <QResizeEvent>
#include <QPropertyAnimation>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QtMath>
#include <QWindow>

#include "base/logging.h"
#include "base/serialization.h"
#include "base/codec/video_quality.h"
#include "base/crypto/secure_memory.h"
#include "base/crypto/secure_string.h"
#include "base/desktop/mouse_cursor.h"
#include "client/desktop/credentials/credential_panel.h"
#include "client/desktop/desktop/desktop_toolbar.h"
#include "client/desktop/desktop/desktop_widget.h"
#include "client/desktop/desktop/script_output_dialog.h"
#include "client/desktop/desktop/statistics_dialog.h"
#include "client/desktop/desktop/task_manager_window.h"
#include "client/desktop/file_dialog.h"
#include "client/storage/profile_store.h"
#include "client/workers/audio_worker.h"
#include "client/workers/network_worker.h"
#include "client/workers/video_worker.h"
#include "common/clipboard.h"
#include "common/desktop_session_constants.h"
#include "common/desktop/msg_box.h"
#include "proto/desktop_audio.h"
#include "proto/desktop_channel.h"
#include "proto/desktop_clipboard.h"
#include "proto/desktop_control.h"
#include "proto/desktop_cursor.h"
#include "proto/desktop_input.h"
#include "proto/desktop_screen.h"
#include "proto/desktop_tools.h"
#include "proto/desktop_user.h"
#include "proto/desktop_video.h"
#include "proto/peer.h"
#include "proto/task_manager.h"

namespace {

const quint32 kWheelMask =
    proto::input::MouseEvent::WHEEL_DOWN | proto::input::MouseEvent::WHEEL_UP;

// Mouse move events are coalesced and flushed at this fixed rate to cap the outgoing event stream
// from high-polling-rate mice. Button and wheel events bypass coalescing and are sent immediately.
const MilliSeconds kMouseFlushInterval{ 20 }; // 50Hz

const char kToolBarKey[] = "toolbar";
const char kWindowScreenKey[] = "window_screen";

//--------------------------------------------------------------------------------------------------
QSize scaledSize(const QSize& source_size, int scale)
{
    if (scale == -1)
        return source_size;

    int width = int(double(source_size.width() * scale) / 100.0);
    int height = int(double(source_size.height() * scale) / 100.0);

    return QSize(width, height);
}

} // namespace

//--------------------------------------------------------------------------------------------------
DesktopWindow::DesktopWindow(const proto::control::Config& desktop_config, QWidget* parent)
    : ClientWindow(proto::peer::SESSION_TYPE_DESKTOP, parent),
      desktop_config_(desktop_config)
{
    LOG(INFO) << "Ctor";

    setMinimumSize(500, 400);

    desktop_ = new DesktopWidget(this);

    scroll_area_ = new QScrollArea(this);
    scroll_area_->setAlignment(Qt::AlignCenter);
    scroll_area_->setFrameShape(QFrame::NoFrame);
    scroll_area_->setWidget(desktop_);
    scroll_area_->viewport()->setStyleSheet("background-color: rgb(25, 25, 25);");

    layout_ = new QHBoxLayout(this);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->addWidget(scroll_area_);

    toolbar_ = new DesktopToolBar(scroll_area_);
    toolbar_->installEventFilter(this);

    credential_panel_ = new CredentialPanel(this);
    connect(credential_panel_, &CredentialPanel::sig_credentialSelected,
            this, [this](qint64 credential_id, const QString& user_name, const SecureString& password)
    {
        setOsCredentialId(credential_id);
        onSendCredentials(SecureString(user_name), password);
    });

    resize_timer_ = new QTimer(this);
    connect(resize_timer_, &QTimer::timeout, this, &DesktopWindow::onResizeTimer);

    scroll_timer_ = new QTimer(this);
    connect(scroll_timer_, &QTimer::timeout, this, &DesktopWindow::onScrollTimer);

    // Keeps running while the mouse moves (no per-tick restart) and stops itself once there is
    // nothing left to flush (see onMouseFlushTimer).
    mouse_timer_ = new QTimer(this);
    mouse_timer_->setInterval(kMouseFlushInterval);
    mouse_timer_->setTimerType(Qt::PreciseTimer);
    connect(mouse_timer_, &QTimer::timeout, this, &DesktopWindow::onMouseFlushTimer);

    desktop_->enableKeyCombinations(!desktop_config_.disable_key_combinations());
    toolbar_->setVideoQuality(videoQuality(), advanced_video_quality_);
    toolbar_->setSendKeyCombinations(!desktop_config_.disable_key_combinations());
    toolbar_->setVolume(static_cast<int>(desktop_config_.audio_volume()));
    desktop_->enableRemoteCursorPosition(desktop_config_.cursor_position());

    connect(toolbar_, &DesktopToolBar::sig_keyCombination, desktop_, &DesktopWidget::executeKeyCombination);
    connect(toolbar_, &DesktopToolBar::sig_sendKeyCombinationsChanged, desktop_, &DesktopWidget::enableKeyCombinations);
    connect(toolbar_, &DesktopToolBar::sig_volumeChanged, this, &DesktopWindow::onVolumeChanged);
    connect(toolbar_, &DesktopToolBar::sig_switchToAutosize, this, &DesktopWindow::onAutosizeWindow);
    connect(toolbar_, &DesktopToolBar::sig_takeScreenshot, this, &DesktopWindow::onTakeScreenshot);
    connect(toolbar_, &DesktopToolBar::sig_scaleChanged, this, [this]()
    {
        const bool was_native = nativeResolution();
        desktop_->setPixelPerfect(toolbar_->pixelPerfect());
        onScaleDesktop();
        if (was_native != nativeResolution())
            updateVideoConfig(was_native);
    });
    connect(toolbar_, &DesktopToolBar::sig_qualityChanged, this, [this](quint32 quality)
    {
        if (quality != VideoQuality::negotiated(quality, advanced_video_quality_))
            return;

        const bool changed = quality != videoQuality();
        const bool was_native = nativeResolution();
        // An explicit preset selection supersedes the legacy native-resolution checkbox.
        desktop_config_.set_quality(quality);
        desktop_config_.set_disable_preferred_size(false);
        if (changed || was_native != nativeResolution())
            updateVideoConfig(was_native);
    });
    connect(toolbar_, &DesktopToolBar::sig_minimizeSession, this, [this]()
    {
        LOG(INFO) << "Minimize from full screen";
        is_minimized_from_full_screen_ = true;
        emit sig_minimizeRequested();
    });
    connect(toolbar_, &DesktopToolBar::sig_closeSession, this, &DesktopWindow::close);
    connect(toolbar_, &DesktopToolBar::sig_showHidePanel, this, &DesktopWindow::onShowHidePanel);

    connect(toolbar_, &DesktopToolBar::sig_screenSelected, this, &DesktopWindow::onCurrentScreenChanged);
    connect(toolbar_, &DesktopToolBar::sig_powerControl,
            this, [this](proto::power::Control::Action action, bool wait)
    {
        switch (action)
        {
            case proto::power::Control::ACTION_REBOOT:
            case proto::power::Control::ACTION_REBOOT_SAFE_MODE:
                sessionState()->setAutoReconnect(wait);
                break;

            default:
                break;
        }

        onPowerControl(action);
    });

    connect(toolbar_, &DesktopToolBar::sig_startTaskManager, this, [this]()
    {
        if (!task_manager_)
        {
            task_manager_ = new TaskManagerWindow();
            task_manager_->setAttribute(Qt::WA_DeleteOnClose);

            // The task manager talks to the host directly over its own channel
            // (CHANNEL_ID_TASK_MANAGER == 11) via the network worker.
            connect(networkWorker(), &NetworkWorker::sig_channel_11, task_manager_,
                    &TaskManagerWindow::onNetworkMessage, Qt::QueuedConnection);
            connect(task_manager_, &TaskManagerWindow::sig_sendMessage, networkWorker(),
                    &NetworkWorker::onSendMessage, Qt::QueuedConnection);
        }

        task_manager_->show();
        task_manager_->activateWindow();
    });

    connect(toolbar_, &DesktopToolBar::sig_executeTool, this, [this](qint32 tool_id)
    {
        proto::tools::ClientToHost message;
        message.mutable_execute_tool()->set_id(tool_id);
        sendMessage(proto::desktop::CHANNEL_ID_TOOLS, serialize(message));
    });

    connect(toolbar_, &DesktopToolBar::sig_executeScript, this, [this](qint32 script_id)
    {
        proto::tools::ClientToHost message;
        proto::tools::ExecuteScript* execute_script = message.mutable_execute_script();
        execute_script->set_id(script_id);
        execute_script->set_columns(ScriptOutputDialog::kColumns);
        execute_script->set_rows(ScriptOutputDialog::kRows);
        requested_scripts_.emplace_back(script_id);
        sendMessage(proto::desktop::CHANNEL_ID_TOOLS, serialize(message));
    });

    connect(toolbar_, &DesktopToolBar::sig_startStatistics, this, &DesktopWindow::onMetricsRequest);
    connect(toolbar_, &DesktopToolBar::sig_pasteAsKeystrokes, this, &DesktopWindow::onPasteKeystrokes);
    connect(toolbar_, &DesktopToolBar::sig_switchToFullscreen, this, &DesktopWindow::onSwitchToFullscreen);
    connect(toolbar_, &DesktopToolBar::sig_actionsChanged, this, &DesktopWindow::sig_actionsChanged);

    desktop_->installEventFilter(this);
    scroll_area_->viewport()->installEventFilter(this);

    connect(toolbar_, &DesktopToolBar::sig_startSession, this, [this](proto::peer::SessionType session_type)
    {
        emit sig_connectRequested(sessionState()->host(), session_type);
    });

    connect(toolbar_, &DesktopToolBar::sig_recordingStateChanged, this, [this](bool enable)
    {
        QString file_path;

        if (enable)
            file_path = recordingPath(desktop_config_);

        onRecordingChanged(enable, file_path);
    });

    connect(desktop_, &DesktopWidget::sig_mouseEvent, this, &DesktopWindow::onMouseEvent);
    connect(desktop_, &DesktopWidget::sig_keyEvent, this, &DesktopWindow::onKeyEvent);
    connect(desktop_, &DesktopWidget::sig_textEvent, this, &DesktopWindow::onTextEvent);

    desktop_->setFocus();
}

//--------------------------------------------------------------------------------------------------
DesktopWindow::~DesktopWindow()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::setTabbedMode(bool tabbed)
{
    LOG(INFO) << "Set tabbed mode:" << tabbed;
    toolbar_->setTabbedMode(tabbed);
}

//--------------------------------------------------------------------------------------------------
QList<QPair<Tab::ActionRole, QList<QAction*>>> DesktopWindow::tabActionGroups() const
{
    return toolbar_->tabActionGroups();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::applySettings()
{
    LOG(INFO) << "Apply client settings";

    const bool was_native = nativeResolution();

    const ProfileConfig profile = ProfileStore().hostProfile(sessionState()->host());
    sessionState()->setProfile(profile);

    desktop_config_ = profile.desktopConfig();
    onDesktopConfigChanged(desktop_config_);

    desktop_->enableRemoteCursorPosition(desktop_config_.cursor_position());
    if (!desktop_config_.cursor_shape())
        desktop_->setCursorShape(QPixmap(), QPoint());

    desktop_->enableKeyCombinations(!desktop_config_.disable_key_combinations());
    toolbar_->setSendKeyCombinations(!desktop_config_.disable_key_combinations());
    toolbar_->setVolume(static_cast<int>(desktop_config_.audio_volume()));

    if (nativeResolution())
        resize_timer_->stop();
    else if (was_native && !screen_size_.isEmpty())
        onResizeTimer();
}

//--------------------------------------------------------------------------------------------------
QVariantMap DesktopWindow::saveState() const
{
    QVariantMap state;
    state.insert(kToolBarKey, toolbar_->saveState());
    state.insert(kWindowScreenKey, isWindow() ? screen()->geometry() : window_screen_rect_);
    return state;
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::restoreState(const QVariantMap& state)
{
    const bool was_native = nativeResolution();
    toolbar_->restoreState(state.value(kToolBarKey).toMap());
    desktop_->setPixelPerfect(toolbar_->pixelPerfect());
    onScaleDesktop();
    if (!screen_size_.isEmpty() && was_native != nativeResolution())
        updateVideoConfig(was_native);

    window_screen_rect_ = state.value(kWindowScreenKey).toRect();
    if (!isWindow())
        return;

    QScreen* target_screen = nullptr;
    if (window_screen_rect_.isValid())
        target_screen = QApplication::screenAt(window_screen_rect_.center());
    if (!target_screen)
        target_screen = screen();

    const QRect available_rect = target_screen->availableGeometry();
    resize(size().boundedTo(available_rect.size()));
    move(available_rect.center() - rect().center());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onInternalReset()
{
    LOG(INFO) << "Internal reset";

    advanced_video_quality_ = false;
    toolbar_->setVideoQuality(videoQuality(), advanced_video_quality_);
    toolbar_->setToolList(proto::tools::ToolList());
    credential_panel_->onDismiss();

    if (task_manager_)
    {
        LOG(INFO) << "Close Task Manager window";
        task_manager_->close();
    }

    if (statistics_dialog_)
    {
        LOG(INFO) << "Close Statistics window";
        statistics_dialog_->close();
    }

    if (script_output_dialog_)
    {
        LOG(INFO) << "Close Script Output window";
        script_output_dialog_->close();
    }

    stopped_script_id_ = -1;
    requested_scripts_.clear();

    if (resize_timer_)
        resize_timer_->stop();
    screen_size_ = QSize();
    if (scroll_timer_)
        scroll_timer_->stop();
    scroll_delta_ = QPoint();

    if (mouse_timer_)
        mouse_timer_->stop();
    pending_mouse_event_.reset();
    last_pos_x_ = 0;
    last_pos_y_ = 0;
    last_mask_ = 0;
    send_mouse_count_ = 0;
    drop_mouse_count_ = 0;
    send_key_count_ = 0;
    send_text_count_ = 0;

    wheel_angle_ = QPoint();

    desktop_->setDesktopFrame(SharedFrame());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onRegisterWorkers()
{
    LOG(INFO) << "Register workers";

    std::unique_ptr<AudioWorker> audio_worker = std::make_unique<AudioWorker>();
    audio_worker_ = audio_worker.get();
    addWorker(std::move(audio_worker));

    std::unique_ptr<VideoWorker> video_worker = std::make_unique<VideoWorker>();
    video_worker_ = video_worker.get();
    addWorker(std::move(video_worker));

    NetworkWorker* network_worker = networkWorker();

    connect(network_worker, &NetworkWorker::sig_channel_2, this, &DesktopWindow::onScreenMessage,
            Qt::QueuedConnection);
    connect(network_worker, &NetworkWorker::sig_channel_1, this, &DesktopWindow::onControlMessage,
            Qt::QueuedConnection);
    connect(network_worker, &NetworkWorker::sig_channel_6, this, &DesktopWindow::onClipboardMessage,
            Qt::QueuedConnection);
    connect(network_worker, &NetworkWorker::sig_channel_10, this, &DesktopWindow::onFileMessage,
            Qt::QueuedConnection);
    connect(network_worker, &NetworkWorker::sig_channel_12, this, &DesktopWindow::onToolsMessage,
            Qt::QueuedConnection);

    connect(this, &DesktopWindow::sig_cursorConfigChanged, video_worker_, &VideoWorker::onCursorConfigChanged,
            Qt::QueuedConnection);
    connect(this, &DesktopWindow::sig_audioVolumeChanged, audio_worker_, &AudioWorker::onVolumeChanged,
            Qt::QueuedConnection);

    connect(video_worker_, &VideoWorker::sig_frameError, this, &DesktopWindow::onFrameError,
            Qt::QueuedConnection);
    connect(video_worker_, &VideoWorker::sig_frameChanged, this, &DesktopWindow::onFrameChanged,
            Qt::QueuedConnection);
    connect(video_worker_, &VideoWorker::sig_drawFrame, this, &DesktopWindow::onDrawFrame,
            Qt::QueuedConnection);
    connect(video_worker_, &VideoWorker::sig_mouseCursorChanged, this, &DesktopWindow::onMouseCursorChanged,
            Qt::QueuedConnection);
    connect(video_worker_, &VideoWorker::sig_cursorPositionChanged, this, &DesktopWindow::onCursorPositionChanged,
            Qt::QueuedConnection);
    connect(video_worker_, &VideoWorker::sig_recordingStopped, this, [this](const QString& error_text)
    {
        toolbar_->startRecording(false);
        if (!error_text.isEmpty())
            MsgBox::warning(this, error_text);
    }, Qt::QueuedConnection);

    connect(toolbar_, &DesktopToolBar::sig_switchSession, this, &DesktopWindow::onSwitchSession,
            Qt::UniqueConnection);

    // Push the initial cursor configuration; refreshed later on every applySettings.
    emit sig_cursorConfigChanged(desktop_config_.cursor_shape(), desktop_config_.cursor_position());
    emit sig_audioVolumeChanged(static_cast<int>(desktop_config_.audio_volume()));

    // Created only when enabled to avoid monitoring the local clipboard.
    clipboard_.reset(desktop_config_.clipboard() ? Clipboard::create(this) : nullptr);
    if (clipboard_)
    {
        connect(clipboard_, &Clipboard::sig_clipboardEvent, this, &DesktopWindow::onClipboardEvent);
        connect(clipboard_, &Clipboard::sig_localFileListChanged,
                this, &DesktopWindow::onClipboardLocalFileListChanged);
        connect(clipboard_, &Clipboard::sig_fileDataRequest,
                this, &DesktopWindow::onClipboardFileDataRequest);
        clipboard_->start();
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onSessionStarted()
{
    LOG(INFO) << "Desktop session started";

    start_time_ = Clock::now();

    // The window outlives a single connection; drop the previous session's transfer before the new
    // one (a reconnect goes through onRegisterWorkers/onSessionStarted again).
    delete clipboard_file_transfer_;
    clipboard_file_transfer_ = new ClipboardFileTransfer(this);

    connect(clipboard_file_transfer_, &ClipboardFileTransfer::sig_sendMessage,
            this, [this](const QByteArray& buffer)
    {
        sendMessage(proto::desktop::CHANNEL_ID_FILE, buffer);
    });

    if (clipboard_)
    {
        connect(clipboard_file_transfer_, &ClipboardFileTransfer::sig_fileDataChunk,
                clipboard_, &Clipboard::addFileData);
    }

    emit sig_showRequested();
    toolbar_->enableTextChat(true);
    toolbar_->enableTerminal(true);
    toolbar_->enableSystemInfo(true);

    sendCapabilities();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::resizeEvent(QResizeEvent* event)
{
    int panel_width = toolbar_->width();
    int window_width = width();

    QPoint new_pos;
    new_pos.setX(((window_width * panel_pos_x_) / 100) - (panel_width / 2));
    new_pos.setY(0);

    if (new_pos.x() < 0)
        new_pos.setX(0);
    else if (new_pos.x() > (window_width - panel_width))
        new_pos.setX(window_width - panel_width);

    toolbar_->move(new_pos);
    onScaleDesktop();

    QWidget::resizeEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::leaveEvent(QEvent* event)
{
    if (scroll_timer_->isActive())
        scroll_timer_->stop();

    QWidget::leaveEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::focusOutEvent(QFocusEvent* event)
{
    LOG(INFO) << "Focus out event";
    desktop_->userLeftFromWindow();
    QWidget::focusOutEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::closeEvent(QCloseEvent* event)
{
    LOG(INFO) << "Close event";

    if (task_manager_)
    {
        LOG(INFO) << "Close Task Manager window";
        task_manager_->close();
    }

    ClientWindow::closeEvent(event);
}

//--------------------------------------------------------------------------------------------------
bool DesktopWindow::eventFilter(QObject* object, QEvent* event)
{
    if (object == desktop_)
    {
        if (event->type() == QEvent::DevicePixelRatioChange)
            onScaleDesktop();

        if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)
        {
            QKeyEvent* key_event = static_cast<QKeyEvent*>(event);
            if (key_event->key() == Qt::Key_Tab || key_event->key() == Qt::Key_Backtab)
            {
                desktop_->doKeyEvent(key_event);
                return true;
            }
        }

        return false;
    }
    else if (object == scroll_area_->viewport())
    {
        if (event->type() == QEvent::Wheel)
        {
            QWheelEvent* wheel_event = static_cast<QWheelEvent*>(event);

            // High-resolution mice or touchpads may generate small mouse wheel angles (eg 2
            // degrees). We accumulate the rotation angle until it becomes 120 degrees. Each axis is
            // accumulated and flushed independently so a diagonal scroll produces separate vertical
            // and horizontal events.
            wheel_angle_ += wheel_event->angleDelta();

            const int step = QWheelEvent::DefaultDeltasPerStep;
            const QPointF pos = desktop_->mapFrom(scroll_area_->viewport(), wheel_event->position());

            if (wheel_angle_.y() >= step || wheel_angle_.y() <= -step)
            {
                desktop_->doMouseEvent(wheel_event->type(), wheel_event->buttons(), pos,
                                       QPoint(0, wheel_angle_.y()));
                wheel_angle_.setY(0);
            }

            if (wheel_angle_.x() >= step || wheel_angle_.x() <= -step)
            {
                desktop_->doMouseEvent(wheel_event->type(), wheel_event->buttons(), pos,
                                       QPoint(wheel_angle_.x(), 0));
                wheel_angle_.setX(0);
            }
            return true;
        }
    }
    else if (object == toolbar_)
    {
        if (event->type() == QEvent::Resize)
        {
            int panel_width = toolbar_->width();
            int window_width = width();

            QPoint new_pos;
            new_pos.setX(((window_width * panel_pos_x_) / 100) - (panel_width / 2));
            new_pos.setY(0);

            if (new_pos.x() < 0)
                new_pos.setX(0);
            else if (new_pos.x() > (window_width - panel_width))
                new_pos.setX(window_width - panel_width);

            toolbar_->move(new_pos);
        }
        else if (event->type() == QEvent::Leave)
        {
            desktop_->setFocus();
        }
        else if (!toolbar_->isPanelHidden())
        {
            if (event->type() == QEvent::MouseButtonPress)
            {
                QMouseEvent* mouse_event = static_cast<QMouseEvent*>(event);
                if (mouse_event->button() == Qt::RightButton)
                {
                    start_panel_pos_.emplace(mouse_event->pos());
                    return true;
                }
            }
            else if (event->type() == QEvent::MouseButtonRelease)
            {
                QMouseEvent* mouse_event = static_cast<QMouseEvent*>(event);
                if (mouse_event->button() == Qt::RightButton)
                {
                    start_panel_pos_.reset();
                    return true;
                }
            }
            else if (event->type() == QEvent::MouseMove)
            {
                QMouseEvent* mouse_event = static_cast<QMouseEvent*>(event);
                if ((mouse_event->buttons() & Qt::RightButton) && start_panel_pos_.has_value())
                {
                    QPoint diff = mouse_event->pos() - *start_panel_pos_;
                    QPoint new_pos = QPoint(toolbar_->pos().x() + diff.x(), 0);
                    int panel_width = toolbar_->width();
                    int window_width = width();

                    if (new_pos.x() < 0)
                        new_pos.setX(0);
                    else if (new_pos.x() > (window_width - panel_width))
                        new_pos.setX(window_width - panel_width);

                    panel_pos_x_ = ((new_pos.x() + (panel_width / 2)) * 100) / window_width;
                    toolbar_->move(new_pos);
                    return true;
                }
            }
        }
    }

#if defined(Q_OS_MACOS)
    QWindow* window = windowHandle();
    if (object == window && event->type() == QEvent::WindowStateChange)
    {
        QWindowStateChangeEvent* state_event = static_cast<QWindowStateChangeEvent*>(event);
        Qt::WindowStates old_state = state_event->oldState();
        Qt::WindowStates new_state = window->windowStates();

        if (is_minimized_from_full_screen_)
        {
            // macOS leaves full screen before it minimizes a window and restores the window without it.
            if ((old_state & Qt::WindowMinimized) && !(new_state & Qt::WindowMinimized))
            {
                LOG(INFO) << "Restored after minimizing from full screen";
                is_minimized_from_full_screen_ = false;
                QMetaObject::invokeMethod(this, &DesktopWindow::showFullScreen, Qt::QueuedConnection);
            }
        }
        else if ((old_state & Qt::WindowFullScreen) && !(new_state & Qt::WindowFullScreen))
        {
            LOG(INFO) << "Full screen left";
            window->removeEventFilter(this);
            toolbar_->resetFullscreenButton();

            // Returning the session to its tab destroys |window| while it still handles this event,
            // so the container is asked later.
            QMetaObject::invokeMethod(this, [this]() { emit sig_fullscreenRequested(false); }, Qt::QueuedConnection);
        }
    }
#endif // defined(Q_OS_MACOS)

    return QWidget::eventFilter(object, event);
}

//--------------------------------------------------------------------------------------------------
QSize DesktopWindow::mcpFrameSize() const
{
    return desktop_->frameSize();
}

//--------------------------------------------------------------------------------------------------
QImage DesktopWindow::mcpScreenshot() const
{
    return desktop_->frameImage();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::mcpSendMouseEvent(const proto::input::MouseEvent& event)
{
    sendMouseEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::mcpSendKeyEvent(quint32 usb_keycode, bool pressed)
{
    desktop_->doKeyEvent(usb_keycode, pressed);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::mcpSendText(const QString& text)
{
    onTextEvent(text);
}

//--------------------------------------------------------------------------------------------------
proto::screen::ScreenList DesktopWindow::mcpScreenList() const
{
    return screen_list_;
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::mcpSelectScreen(const proto::screen::Screen& screen)
{
    onCurrentScreenChanged(screen);
}

//--------------------------------------------------------------------------------------------------
McpController::SignInResult DesktopWindow::mcpSignIn()
{
    if (credential_panel_->isHidden())
        return McpController::SignInResult::NOT_REQUESTED;

    return credential_panel_->signIn() ? McpController::SignInResult::STARTED :
                                         McpController::SignInResult::NOT_SELECTED;
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onScreenMessage(const QByteArray& buffer)
{
    proto::screen::HostToClient message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Unable to parse screen message";
        return;
    }

    if (message.has_screen_list())
        onScreenListChanged(message.screen_list());
    else
        LOG(WARNING) << "Unhandled screen message";
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onControlMessage(const QByteArray& buffer)
{
    proto::control::HostToClient message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Unable to parse control message";
        return;
    }

    if (message.has_capabilities())
    {
        readCapabilities(message.capabilities());
    }
    else if (message.has_session_list())
    {
        LOG(INFO) << "Received:" << message.session_list();
        onSessionListChanged(message.session_list());
    }
    else if (message.has_credentials_request())
    {
        readCredentialsRequest(message.credentials_request());
    }
    else
    {
        LOG(ERROR) << "Unhandled service message from host";
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onClipboardMessage(const QByteArray& buffer)
{
    proto::clipboard::HostToClient message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Unable to parse clipboard message";
        return;
    }

    if (message.has_event())
        readClipboardEvent(message.event());
    else
        LOG(ERROR) << "Unhandled clipboard message from host";
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onFileMessage(const QByteArray& buffer)
{
    if (clipboard_file_transfer_)
        clipboard_file_transfer_->onIncomingMessage(buffer);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onToolsMessage(const QByteArray& buffer)
{
    proto::tools::HostToClient message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Unable to parse tools message";
        return;
    }

    if (message.has_tool_list())
        toolbar_->setToolList(message.tool_list());
    else if (message.has_script_output())
        readScriptOutput(message.script_output());
    else if (message.has_script_result())
        readScriptResult(message.script_result());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onFrameError(proto::video::ErrorCode error_code)
{
    if (!desktop_->hasFrame())
        desktop_->resize(scroll_area_->viewport()->size());

    desktop_->setDesktopFrameError(error_code);
    desktop_->update();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onFrameChanged(const QSize& screen_size, SharedFrame frame)
{
    screen_size_ = screen_size;
    LOG(INFO) << "Screen size changed:" << screen_size_;

    bool has_old_frame = desktop_->hasFrame();

    desktop_->setDesktopFrame(std::move(frame));
    onScaleDesktop();

    if (!has_old_frame)
    {
        LOG(INFO) << "Resize window (first frame)";
        onAutosizeWindow();

        // If the parameters indicate that it is necessary to record the connection session, then we
        // start recording.
        if (desktop_config_.record_sessions())
        {
            LOG(INFO) << "Auto-recording enabled";
            toolbar_->startRecording(true);
        }
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onDrawFrame(const QList<QRect>& dirty_rects)
{
    desktop_->drawDesktopFrame(dirty_rects);
    toolbar_->update();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onMouseCursorChanged(std::shared_ptr<MouseCursor> mouse_cursor)
{
    int width = mouse_cursor->width();
    int height = mouse_cursor->height();

    QImage image(reinterpret_cast<const uchar*>(mouse_cursor->constImage().data()), width, height,
                 mouse_cursor->stride(), QImage::Format::Format_ARGB32);
    QPoint hotspot(mouse_cursor->hotSpotX(), mouse_cursor->hotSpotY());

    const QPoint& dpi = mouse_cursor->constDpi();
    if (dpi.x() != MouseCursor::kDefaultDpiX || dpi.y() != MouseCursor::kDefaultDpiY)
    {
        const double scale_x = double(MouseCursor::kDefaultDpiX) / double(dpi.x());
        const double scale_y = double(MouseCursor::kDefaultDpiY) / double(dpi.y());

        image = image.scaled(qMax(qRound(width * scale_x), 1), qMax(qRound(height * scale_y), 1),
                             Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        hotspot = QPoint(qRound(hotspot.x() * scale_x), qRound(hotspot.y() * scale_y));
    }

    desktop_->setCursorShape(QPixmap::fromImage(image), hotspot);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onCursorPositionChanged(const proto::cursor::Position& position)
{
    if (!desktop_->hasFrame())
        return;

    const QSize frame_size = desktop_->frameSize();

    desktop_->setCursorPosition(QPointF(double(position.x()) / double(frame_size.width()),
                                        double(position.y()) / double(frame_size.height())));
    desktop_->update();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onCurrentScreenChanged(const proto::screen::Screen& screen)
{
    LOG(INFO) << "Current screen changed:" << screen.id();

    proto::screen::ClientToHost message;
    message.mutable_screen()->CopyFrom(screen);
    sendMessage(proto::desktop::CHANNEL_ID_SCREEN, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onRecordingChanged(bool enable, const QString& file_path)
{
    proto::user::ClientToHost message;
    proto::user::VideoRecording* video_recording = message.mutable_video_recording();

    if (enable)
    {
        LOG(INFO) << "Video recording is enabled:" << file_path;
        video_recording->set_action(proto::user::VideoRecording::ACTION_STARTED);
    }
    else
    {
        LOG(INFO) << "Video recording is disabled";
        video_recording->set_action(proto::user::VideoRecording::ACTION_STOPPED);
    }

    // The video worker writes the video and audio packets of the host to a file while the recording is on.
    const QString computer_name = sessionState()->computerName();
    QMetaObject::invokeMethod(video_worker_,
        [worker = video_worker_, enable, file_path, computer_name]()
    {
        worker->onSetRecording(enable, file_path, computer_name);
    }, Qt::QueuedConnection);

    sendMessage(proto::desktop::CHANNEL_ID_USER, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onPowerControl(proto::power::Control::Action action)
{
    proto::power::ClientToHost message;
    message.mutable_power_control()->set_action(action);
    sendMessage(proto::desktop::CHANNEL_ID_POWER, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onSwitchSession(quint32 session_id)
{
    proto::control::ClientToHost message;
    proto::control::SwitchSession* switch_session = message.mutable_switch_session();
    switch_session->set_session_id(session_id);

    LOG(INFO) << "Send:" << *switch_session;
    sendMessage(proto::desktop::CHANNEL_ID_CONTROL, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onVolumeChanged(int percent)
{
    const bool is_audio_enabled = desktop_config_.audio_volume() > 0;

    desktop_config_.set_audio_volume(static_cast<quint32>(percent));
    emit sig_audioVolumeChanged(percent);

    if (!is_audio_enabled && percent > 0)
        sendConfig(desktop_config_);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onSendCredentials(const SecureString& username, const SecureString& password)
{
    proto::control::ClientToHost message;
    proto::control::Credentials* credentials = message.mutable_credentials();
    credentials->set_username(username.toString().toStdString());
    credentials->set_password(password.toString().toStdString());

    sendMessage(proto::desktop::CHANNEL_ID_CONTROL, serialize(message));

    memZero(credentials->mutable_username());
    memZero(credentials->mutable_password());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onClipboardEvent(const proto::clipboard::Event& event)
{
    if (!desktop_config_.clipboard())
        return;

    ++send_clipboard_count_;

    if (Clipboard::findFormat(event, Clipboard::kMimeTypeFileList) && !file_clipboard_supported_)
    {
        LOG(WARNING) << "File clipboard is not supported by remote side, skipping file list";
        return;
    }

    proto::clipboard::ClientToHost message;
    message.mutable_event()->CopyFrom(event);
    sendMessage(proto::desktop::CHANNEL_ID_CLIPBOARD, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onClipboardLocalFileListChanged(const QVector<LocalFileEntry>& files)
{
    if (clipboard_file_transfer_)
        clipboard_file_transfer_->setLocalFileList(files);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onClipboardFileDataRequest(int file_index)
{
    if (clipboard_file_transfer_)
        clipboard_file_transfer_->requestFileData(file_index);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onMetricsRequest()
{
    if (!statistics_dialog_)
    {
        LOG(INFO) << "Statistics dialog not created yet";

        statistics_dialog_ = new StatisticsDialog(this);
        statistics_dialog_->setAttribute(Qt::WA_DeleteOnClose);

        QString computer_name = sessionState()->computerName();
        if (computer_name.isEmpty())
            computer_name = sessionState()->hostAddress();

        statistics_dialog_->setWindowTitle(
            statistics_dialog_->windowTitle() + " - " + computer_name);

        connect(statistics_dialog_, &StatisticsDialog::sig_metricsRequired,
                this, &DesktopWindow::onMetricsRequest);

        // Each worker is the source of its own metrics; feed them straight to the dialog slots.
        connect(networkWorker(), &NetworkWorker::sig_metrics,
                statistics_dialog_, &StatisticsDialog::onNetworkMetrics);
        connect(video_worker_, &VideoWorker::sig_metrics,
                statistics_dialog_, &StatisticsDialog::onVideoMetrics);
        connect(audio_worker_, &AudioWorker::sig_metrics,
                statistics_dialog_, &StatisticsDialog::onAudioMetrics);

        statistics_dialog_->show();
        statistics_dialog_->activateWindow();
    }

    // The network, video and audio rows are fed to the dialog directly by the workers; here we push
    // only the session-level counters that no worker owns.
    const Seconds duration = DurationCast<Seconds>(Clock::now() - start_time_);

    statistics_dialog_->setDuration(duration);
    statistics_dialog_->setClipboardMetrics(read_clipboard_count_, send_clipboard_count_);
    statistics_dialog_->setMouseMetrics(send_mouse_count_, drop_mouse_count_);
    statistics_dialog_->setKeyMetrics(send_key_count_);
    statistics_dialog_->setTextMetrics(send_text_count_);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onMouseEvent(const QPointF& pos, quint32 mask)
{
    if (toolbar_->autoScrolling() && (desktop_->pixelPerfect() || toolbar_->scale() != -1))
    {
        QPoint cursor = desktop_->mapTo(scroll_area_, pos.toPoint());
        QRect client_area = scroll_area_->rect();

        QScrollBar* hscrollbar = scroll_area_->horizontalScrollBar();
        QScrollBar* vscrollbar = scroll_area_->verticalScrollBar();

        if (!hscrollbar->isHidden())
            client_area.setHeight(client_area.height() - hscrollbar->height());

        if (!vscrollbar->isHidden())
            client_area.setWidth(client_area.width() - vscrollbar->width());

        scroll_delta_.setX(0);
        scroll_delta_.setY(0);

        static const int kThresholdDistance = 80;
        static const int kStep = 10;

        if (client_area.width() < desktop_->width())
        {
            if (cursor.x() > client_area.width() - kThresholdDistance)
                scroll_delta_.setX(kStep);
            else if (cursor.x() < kThresholdDistance)
                scroll_delta_.setX(-kStep);
        }

        if (client_area.height() < desktop_->height())
        {
            if (cursor.y() > client_area.height() - kThresholdDistance)
                scroll_delta_.setY(kStep);
            else if (cursor.y() < kThresholdDistance)
                scroll_delta_.setY(-kStep);
        }

        if (!scroll_delta_.isNull())
        {
            if (!scroll_timer_->isActive())
                scroll_timer_->start(MilliSeconds(15));
        }
        else if (scroll_timer_->isActive())
        {
            scroll_timer_->stop();
        }
    }
    else if (scroll_timer_->isActive())
    {
        scroll_timer_->stop();
    }

    if (desktop_->hasFrame())
    {
        const QSize frame_size = desktop_->frameSize();
        const QPoint pixel = desktop_->framePosition(pos);

        proto::input::MouseEvent out_event;

        out_event.set_mask(mask);
        out_event.set_x(pixel.x());
        out_event.set_y(pixel.y());
        out_event.set_frame_width(frame_size.width());
        out_event.set_frame_height(frame_size.height());

        // Button and wheel changes must reach the host immediately and in order, so they bypass
        // coalescing. Such an event already carries the latest position, so any queued move is
        // redundant.
        if ((out_event.mask() & ~kWheelMask) != last_mask_ || (out_event.mask() & kWheelMask) != 0)
        {
            pending_mouse_event_.reset();
            sendMouseEvent(out_event);
        }
        else
        {
            // Pure movement: coalesce to the most recent position and flush it on the timer. Every
            // distinct position is kept so the final resting position always reaches the host.
            // A queued move superseded before the flush is counted as dropped.
            if (pending_mouse_event_)
                ++drop_mouse_count_;

            pending_mouse_event_ = out_event;

            if (!mouse_timer_->isActive())
                mouse_timer_->start();
        }
    }

    // In MacOS event Leave does not always come to the widget when the mouse leaves its area.
    if (!toolbar_->isPanelHidden() && !toolbar_->isPanelPinned())
    {
        if (!toolbar_->rect().contains(pos.toPoint()))
            QApplication::postEvent(toolbar_, new QEvent(QEvent::Leave));
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onMouseFlushTimer()
{
    if (!pending_mouse_event_)
    {
        // Nothing moved since the last tick. Stop the repeating timer so it does not wake the system
        // while idle. The next mouse move restarts it.
        mouse_timer_->stop();
        return;
    }

    const proto::input::MouseEvent& event = *pending_mouse_event_;

    // Skip an exact duplicate of the last sent position (scaling can map several local pixels onto
    // the same remote pixel), but never drop a real movement - even a single-pixel one.
    if (event.x() != last_pos_x_ || event.y() != last_pos_y_)
        sendMouseEvent(event);
    else
        ++drop_mouse_count_;

    pending_mouse_event_.reset();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onKeyEvent(quint32 usb_keycode, quint32 flags)
{
    ++send_key_count_;

    proto::input::ClientToHost& message = outgoing_message_.newMessage<proto::input::ClientToHost>();
    proto::input::KeyEvent* event = message.mutable_key();
    event->set_usb_keycode(usb_keycode);
    event->set_flags(flags);

    sendMessage(proto::desktop::CHANNEL_ID_INPUT,
                outgoing_message_.serialize<proto::input::ClientToHost>());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onTextEvent(const QString& text)
{
    ++send_text_count_;

    qsizetype length = qMin(text.size(), kMaxTextEventLength);
    if (length < text.size() && text.at(length - 1).isHighSurrogate())
        --length;

    proto::input::ClientToHost& message = outgoing_message_.newMessage<proto::input::ClientToHost>();
    message.mutable_text()->set_text(text.left(length).toStdString());
    sendMessage(proto::desktop::CHANNEL_ID_INPUT,
                outgoing_message_.serialize<proto::input::ClientToHost>());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onAutosizeWindow()
{
    if (!isWindow())
        return;

    if (screen_size_.isEmpty())
    {
        LOG(INFO) << "Empty screen size";
        return;
    }

    QWidget* top = window();
    QScreen* current_screen = top->screen();
    QRect local_screen_rect = current_screen->availableGeometry();
    const QSize remote_screen_size = desktop_->pixelPerfect() ?
        desktop_->size() : scaledSize(screen_size_, toolbar_->scale());
    const QSize window_size = remote_screen_size + top->frameSize() - top->size();

    if (window_size.width() < local_screen_rect.width() &&
        window_size.height() < local_screen_rect.height())
    {
        LOG(INFO) << "Show normal (screen_size:" << screen_size_
                  << "local_screen_rect:" << local_screen_rect
                  << "window_size:" << window_size
                  << "remote_screen_size:" << remote_screen_size << ")";
        top->showNormal();

        top->resize(remote_screen_size);
        top->move(local_screen_rect.x() + (local_screen_rect.width() / 2 - window_size.width() / 2),
                  local_screen_rect.y() + (local_screen_rect.height() / 2 - window_size.height() / 2));
    }
    else
    {
        LOG(INFO) << "Show maximized (screen_size:" << screen_size_
                  << "local_screen_rect:" << local_screen_rect
                  << "window_size:" << window_size << ")";
        top->showMaximized();
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onTakeScreenshot()
{
    QString selected_filter;
    QString file_path = FileDialog::getSaveFileName(this,
                                                    tr("Save File"),
                                                    tr("PNG Image (*.png);;BMP Image (*.bmp)"),
                                                    &selected_filter);
    if (file_path.isEmpty() || selected_filter.isEmpty())
    {
        LOG(INFO) << "[ACTION] File path not selected";
        return;
    }

    const QImage image = desktop_->frameImage();
    if (image.isNull())
    {
        LOG(INFO) << "No desktop frame";
        return;
    }

    const char* format = nullptr;

    if (selected_filter.contains("*.png"))
        format = "PNG";
    else if (selected_filter.contains("*.bmp"))
        format = "BMP";

    if (!format)
    {
        LOG(INFO) << "File format not selected";
        return;
    }

    if (!image.save(file_path, format))
    {
        LOG(ERROR) << "Unable to save image";
        MsgBox::warning(this, tr("Could not save image"));
    }
    else
    {
        LOG(INFO) << "Image saved to file:" << file_path;
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onScaleDesktop()
{
    if (screen_size_.isEmpty())
    {
        LOG(INFO) << "No screen size";
        return;
    }

    const int scale = toolbar_->scale();
    if (desktop_->pixelPerfect())
    {
        // Layout uses whole device-independent pixels. Round up here, but paint the exact
        // fractional rectangle so no row or column is stretched, duplicated or clipped.
        const QSize frame_size = desktop_->hasFrame() ? desktop_->frameSize() : screen_size_;
        const qreal ratio = desktop_->devicePixelRatioF();
        desktop_->resize(qCeil(frame_size.width() / ratio), qCeil(frame_size.height() / ratio));
    }
    else
    {
        const QSize target = scale == -1 ? size() : scaledSize(screen_size_, scale);
        desktop_->resize(screen_size_.scaled(target, Qt::KeepAspectRatio));
    }

    if (nativeResolution())
        return;

    if (resize_timer_->isActive())
    {
        LOG(INFO) << "Resize timer stopped";
        resize_timer_->stop();
    }

    LOG(INFO) << "Starting resize timer (scale=" << scale << "size=" << size()
              << "target_size=" << desktop_->size() << ")";
    resize_timer_->start(MilliSeconds(500));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onResizeTimer()
{
    resize_timer_->stop();
    if (nativeResolution() || screen_size_.isEmpty())
        return;

    const QSize desktop_size = desktop_->size() * desktop_->devicePixelRatioF();
    LOG(INFO) << "Resize timer timeout (desktop_size=" << desktop_size << ")";

    proto::video::ClientToHost message;
    proto::video::PreferredSize* preferred_size = message.mutable_preferred_size();
    preferred_size->set_width(desktop_size.width());
    preferred_size->set_height(desktop_size.height());
    sendMessage(proto::desktop::CHANNEL_ID_VIDEO, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onScrollTimer()
{
    if (scroll_delta_.x() != 0)
    {
        QScrollBar* scrollbar = scroll_area_->horizontalScrollBar();
        int pos = scrollbar->sliderPosition() + scroll_delta_.x();

        pos = std::max(pos, scrollbar->minimum());
        pos = std::min(pos, scrollbar->maximum());

        scrollbar->setSliderPosition(pos);
    }

    if (scroll_delta_.y() != 0)
    {
        QScrollBar* scrollbar = scroll_area_->verticalScrollBar();
        int pos = scrollbar->sliderPosition() + scroll_delta_.y();

        pos = std::max(pos, scrollbar->minimum());
        pos = std::min(pos, scrollbar->maximum());

        scrollbar->setSliderPosition(pos);
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onPasteKeystrokes()
{
    QClipboard* clipboard = QApplication::clipboard();
    if (clipboard)
    {
        QString text = clipboard->text();
        if (text.isEmpty())
        {
            LOG(INFO) << "Empty clipboard";
            return;
        }

        onTextEvent(text);
    }
    else
    {
        LOG(ERROR) << "QApplication::clipboard failed";
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onShowHidePanel()
{
    QSize start_panel_size = toolbar_->size();
    QSize end_panel_size = toolbar_->sizeHint();

    int start_x = ((width() * panel_pos_x_) / 100) - (start_panel_size.width() / 2);
    int end_x = ((width() * panel_pos_x_) / 100) - (end_panel_size.width() / 2);

    QPropertyAnimation* animation = new QPropertyAnimation(toolbar_, QByteArrayLiteral("geometry"));
    animation->setStartValue(QRect(QPoint(start_x, 0), start_panel_size));
    animation->setEndValue(QRect(QPoint(end_x, 0), end_panel_size));
    animation->setDuration(150);
    animation->start(QPropertyAnimation::DeleteWhenStopped);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onSwitchToFullscreen(bool fullscreen)
{
#if defined(Q_OS_MACOS)
    // macOS leaves full screen with an animation. The session goes back to the container when the
    // window reports the end of it.
    if (!fullscreen && isFullScreen())
    {
        LOG(INFO) << "Leaving full screen";
        if (is_maximized_before_full_screen_)
            showMaximized();
        else
            showNormal();
        return;
    }

    if (fullscreen)
        is_maximized_before_full_screen_ = isMaximized();
#endif // defined(Q_OS_MACOS)

    emit sig_fullscreenRequested(fullscreen);

#if defined(Q_OS_MACOS)
    QWindow* window = windowHandle();
    if (fullscreen && window)
        window->installEventFilter(this);
#endif // defined(Q_OS_MACOS)
}

//--------------------------------------------------------------------------------------------------
quint32 DesktopWindow::videoQuality() const
{
    return VideoQuality::negotiated(desktop_config_.quality(), advanced_video_quality_);
}

//--------------------------------------------------------------------------------------------------
bool DesktopWindow::nativeResolution() const
{
    return desktop_config_.disable_preferred_size() || desktop_->pixelPerfect() ||
        VideoQuality::usesNativeSize(videoQuality());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::updateVideoConfig(bool was_native)
{
    // Keep the requested preset and native-resolution preference across temporary overrides.
    // A previous viewport is never a valid starting size when returning to scaled transmission.
    const bool native = nativeResolution();
    if (native || was_native)
    {
        desktop_config_.clear_preferred_size();
        resize_timer_->stop();
    }
    sendConfig(desktop_config_);
    if (was_native && !native && !screen_size_.isEmpty())
        onResizeTimer();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::sendConfig(const proto::control::Config& config)
{
    proto::control::ClientToHost message;
    auto* effective = message.mutable_config();
    effective->CopyFrom(config);
    effective->set_quality(videoQuality());
    effective->set_disable_preferred_size(nativeResolution());
    if (effective->disable_preferred_size())
        effective->clear_preferred_size();
    toolbar_->setVideoQuality(videoQuality(), advanced_video_quality_);
    LOG(INFO) << "Send:" << *effective;
    sendMessage(proto::desktop::CHANNEL_ID_CONTROL, serialize(message));
    sendSessionListRequest();
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::sendCapabilities()
{
    proto::control::ClientToHost message;
    proto::control::Capabilities* capabilities = message.mutable_capabilities();

    auto add_flag = [capabilities](const char* name, bool value)
    {
        proto::control::Capabilities::Flag* flag = capabilities->add_flag();
        flag->set_name(name);
        flag->set_value(value);
    };

    add_flag(kFlagVideoVP8, true);
    add_flag(kFlagVideoVP9, true);
    add_flag(kFlagVideoAV1, true);
    add_flag(kFlagAdvancedVideoQuality, true);
    add_flag(kFlagAudioOpus, true);

#if defined(Q_OS_WINDOWS) || defined(Q_OS_MACOS)
    add_flag(kFlagFileClipboard, true);
#endif

    sendMessage(proto::desktop::CHANNEL_ID_CONTROL, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::sendSessionListRequest()
{
    proto::control::ClientToHost message;
    proto::control::SessionsRequest* request = message.mutable_sessions_request();
    request->set_dummy(1);
    sendMessage(proto::desktop::CHANNEL_ID_CONTROL, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::sendMouseEvent(const proto::input::MouseEvent& event)
{
    last_pos_x_ = event.x();
    last_pos_y_ = event.y();
    last_mask_ = event.mask() & ~kWheelMask;

    ++send_mouse_count_;

    proto::input::ClientToHost& message = outgoing_message_.newMessage<proto::input::ClientToHost>();
    message.mutable_mouse()->CopyFrom(event);
    sendMessage(proto::desktop::CHANNEL_ID_INPUT,
                outgoing_message_.serialize<proto::input::ClientToHost>());
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onDesktopConfigChanged(const proto::control::Config& config)
{
    desktop_config_ = config;
    emit sig_cursorConfigChanged(desktop_config_.cursor_shape(), desktop_config_.cursor_position());
    emit sig_audioVolumeChanged(static_cast<int>(desktop_config_.audio_volume()));
    sendConfig(desktop_config_);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::readCapabilities(const proto::control::Capabilities& capabilities)
{
    LOG(INFO) << "Received:" << capabilities;

    const bool was_native = nativeResolution();
    advanced_video_quality_ = false;
    file_clipboard_supported_ = false;
    for (int i = 0; i < capabilities.flag_size(); ++i)
    {
        const proto::control::Capabilities::Flag& flag = capabilities.flag(i);
        if (flag.name() == kFlagFileClipboard)
            file_clipboard_supported_ = flag.value();
        else if (flag.name() == kFlagAdvancedVideoQuality)
            advanced_video_quality_ = flag.value();
    }

    onCapabilitiesChanged(capabilities);
    updateVideoConfig(was_native);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::readClipboardEvent(const proto::clipboard::Event& event)
{
    if (Clipboard::findFormat(event, Clipboard::kMimeTypeFileList) && !file_clipboard_supported_)
    {
        LOG(WARNING) << "File clipboard is not supported by remote side, ignoring file list";
        return;
    }

    if (desktop_config_.clipboard())
    {
        ++read_clipboard_count_;
        if (clipboard_)
            clipboard_->injectClipboardEvent(event);
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::readCredentialsRequest(const proto::control::CredentialsRequest& credentials_request)
{
    LOG(INFO) << "Credentials requested by host (screen_type:" << credentials_request.screen_type()
              << "reason:" << credentials_request.reason() << ")";

    QString message;

    switch (credentials_request.reason())
    {
        case proto::control::CredentialsRequest::REASON_INVALID_CREDENTIALS:
            message = tr("Invalid user name or password.");
            break;
        case proto::control::CredentialsRequest::REASON_PASSWORD_EXPIRED:
            message = tr("The password has expired.");
            break;
        case proto::control::CredentialsRequest::REASON_ACCOUNT_LOCKED:
            message = tr("The account is locked out.");
            break;
        case proto::control::CredentialsRequest::REASON_ACCOUNT_DISABLED:
            message = tr("The account is disabled.");
            break;
        default:
            break;
    }

    credential_panel_->popup(osCredentialId(), message);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::readScriptOutput(const proto::tools::ScriptOutput& script_output)
{
    if (script_output.id() == stopped_script_id_)
        return;

    ScriptOutputDialog* dialog = scriptOutputDialog(script_output.id());
    if (dialog)
        dialog->appendOutput(QByteArray::fromStdString(script_output.data()));
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::readScriptResult(const proto::tools::ScriptResult& script_result)
{
    const qint32 script_id = script_result.id();
    const proto::tools::ScriptResult::Status status = script_result.status();

    LOG(INFO) << "Script" << script_id << "ended (status:" << status << ")";

    if (status == proto::tools::ScriptResult::STATUS_FINISHED)
    {
        if (script_id == stopped_script_id_)
        {
            stopped_script_id_ = -1;
            return;
        }

        ScriptOutputDialog* dialog = scriptOutputDialog(script_id);
        if (dialog)
            dialog->setFinished();
        return;
    }

    if (!requested_scripts_.removeOne(script_id))
    {
        LOG(WARNING) << "Result of a script that was not requested:" << script_id;
        return;
    }

    switch (status)
    {
        case proto::tools::ScriptResult::STATUS_NOT_STARTED:
            MsgBox::warning(this, tr("Unable to run the script on the remote computer."));
            break;
        case proto::tools::ScriptResult::STATUS_BUSY:
            MsgBox::warning(this, tr("Another script is running on the remote computer. Wait for it "
                                     "to finish and try again."));
            break;
        default:
            LOG(WARNING) << "Unknown script status:" << status;
            break;
    }
}

//--------------------------------------------------------------------------------------------------
ScriptOutputDialog* DesktopWindow::scriptOutputDialog(qint32 script_id)
{
    if (script_output_dialog_ && script_output_dialog_->scriptId() == script_id &&
        !script_output_dialog_->isFinished())
    {
        return script_output_dialog_;
    }

    if (!requested_scripts_.removeOne(script_id))
    {
        LOG(WARNING) << "Message for a script that was not requested:" << script_id;
        return nullptr;
    }

    QString script_name = toolbar_->scriptName(script_id);
    if (script_name.isEmpty())
        script_name = tr("Script");

    QString computer_name = sessionState()->computerName();
    if (computer_name.isEmpty())
        computer_name = sessionState()->hostAddress();

    script_output_dialog_ = new ScriptOutputDialog(script_id, this);
    script_output_dialog_->setAttribute(Qt::WA_DeleteOnClose);

    ScriptOutputDialog* dialog = script_output_dialog_;
    connect(dialog, &QDialog::finished, this, [this, dialog]()
    {
        if (dialog->isFinished())
            return;

        LOG(INFO) << "Script Output window closed, stopping script" << dialog->scriptId();
        stopped_script_id_ = dialog->scriptId();

        proto::tools::ClientToHost message;
        message.mutable_stop_script()->set_id(stopped_script_id_);
        sendMessage(proto::desktop::CHANNEL_ID_TOOLS, serialize(message));
    });
    script_output_dialog_->setWindowTitle(script_name + " - " + computer_name);
    script_output_dialog_->show();
    script_output_dialog_->activateWindow();

    return script_output_dialog_;
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onCapabilitiesChanged(const proto::control::Capabilities& capabilities)
{
    HostOs host_os = HostOs::UNKNOWN;
    bool portable = false;
    bool elevated = false;

    for (int i = 0; i < capabilities.flag_size(); ++i)
    {
        const proto::control::Capabilities::Flag& flag = capabilities.flag(i);
        const std::string& name = flag.name();
        bool value = flag.value();

        if (name == kFlagOSWindows)
        {
            toolbar_->enableCtrlAltDelFeature(true);
            toolbar_->enableRebootInSafeMode(true);
            host_os = HostOs::WINDOWS;
        }
        else if (name == kFlagOSMacOS)
            host_os = HostOs::MACOS;
        else if (name == kFlagOSLinux)
            host_os = HostOs::LINUX;
        else if (name == kFlagOSAndroid)
            host_os = HostOs::ANDROID_OS;
        else if (name == kFlagPasteAsKeystrokes)
            toolbar_->enablePasteAsKeystrokesFeature(value);
        else if (name == kFlagPowerControl)
            toolbar_->enablePowerControl(value);
        else if (name == kFlagSelectScreen)
            toolbar_->enableScreenSelect(value);
        else if (name == kFlagTaskManager)
            toolbar_->enableTaskManager(value);
        else if (name == kFlagPortable)
            portable = value;
        else if (name == kFlagElevated)
            elevated = value;
    }

    toolbar_->setHostOs(host_os);
    desktop_->setHostOs(host_os);
    toolbar_->enableWaitForHost(!portable);

    if (portable)
    {
        toolbar_->enableTextChat(false);
        toolbar_->enableTerminal(false);
        toolbar_->enableSystemInfo(false);
        toolbar_->enableRebootInSafeMode(false);

        if (!elevated)
        {
            toolbar_->enableCtrlAltDelFeature(false);
            toolbar_->enablePowerControl(false);
        }
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onScreenListChanged(const proto::screen::ScreenList& screen_list)
{
    screen_list_ = screen_list;
    toolbar_->setScreenList(screen_list);
}

//--------------------------------------------------------------------------------------------------
void DesktopWindow::onSessionListChanged(const proto::control::SessionList& sessions)
{
    toolbar_->setSessionList(sessions);
}
