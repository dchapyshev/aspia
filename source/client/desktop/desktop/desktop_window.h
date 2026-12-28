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

#ifndef CLIENT_DESKTOP_DESKTOP_DESKTOP_WINDOW_H
#define CLIENT_DESKTOP_DESKTOP_DESKTOP_WINDOW_H

#include <QPointer>

#include <optional>

#include "base/scoped_qpointer.h"
#include "base/serialization.h"
#include "base/time_types.h"
#include "base/desktop/shared_frame.h"
#include "client/desktop/client_window.h"
#include "client/mcp/mcp_controller.h"
#include "client/workers/audio_worker.h"
#include "client/workers/video_worker.h"
#include "common/clipboard.h"
#include "common/clipboard_file_transfer.h"
#include "proto/desktop_control.h"
#include "proto/desktop_cursor.h"
#include "proto/desktop_input.h"
#include "proto/desktop_power.h"
#include "proto/desktop_screen.h"

namespace proto::audio {
class Packet;
} // namespace proto::audio

namespace proto::tools {
class ScriptOutput;
class ScriptResult;
} // namespace proto::tools

namespace proto::video {
class Packet;
} // namespace proto::video

class MouseCursor;
class QHBoxLayout;
class QScrollArea;
class QTimer;
class SecureString;

class CredentialPanel;
class DesktopToolBar;
class DesktopWidget;
class ScriptOutputDialog;
class StatisticsDialog;
class TaskManagerWindow;

class DesktopWindow final
    : public ClientWindow,
      public McpController::DesktopWindow
{
    Q_OBJECT

public:
    DesktopWindow(const proto::control::Config& desktop_config, QWidget* parent = nullptr);
    ~DesktopWindow() final;

    // ClientWindow implementation.
    void setTabbedMode(bool tabbed) final;
    QList<QPair<Tab::ActionRole, QList<QAction*>>> tabActionGroups() const final;
    void applySettings() final;
    QVariantMap saveState() const final;
    void restoreState(const QVariantMap& state) final;

signals:
    void sig_cursorConfigChanged(bool shape_enabled, bool position_enabled);
    void sig_audioVolumeChanged(int percent);

protected:
    // ClientWindow implementation.
    void onInternalReset() final;
    void onRegisterWorkers() final;
    void onSessionStarted() final;

    // QWidget implementation.
    void resizeEvent(QResizeEvent* event) final;
    void leaveEvent(QEvent* event) final;
    void focusOutEvent(QFocusEvent* event) final;
    void closeEvent(QCloseEvent* event) final;
    bool eventFilter(QObject* object, QEvent* event) final;

    // McpController::DesktopWindow implementation.
    QSize mcpFrameSize() const final;
    QImage mcpScreenshot() const final;
    void mcpSendMouseEvent(const proto::input::MouseEvent& event) final;
    void mcpSendKeyEvent(quint32 usb_keycode, bool pressed) final;
    void mcpSendText(const QString& text) final;
    proto::screen::ScreenList mcpScreenList() const final;
    void mcpSelectScreen(const proto::screen::Screen& screen) final;
    McpController::SignInResult mcpSignIn() final;

private slots:
    // Incoming session channels (video/audio/cursor are parsed by the workers).
    void onScreenMessage(const QByteArray& buffer);
    void onControlMessage(const QByteArray& buffer);
    void onClipboardMessage(const QByteArray& buffer);
    void onFileMessage(const QByteArray& buffer);
    void onToolsMessage(const QByteArray& buffer);

    // Video worker feedback.
    void onFrameError(proto::video::ErrorCode error_code);
    void onFrameChanged(const QSize& screen_size, SharedFrame frame);
    void onDrawFrame(const QList<QRect>& dirty_rects);
    void onMouseCursorChanged(std::shared_ptr<MouseCursor> mouse_cursor);
    void onCursorPositionChanged(const proto::cursor::Position& position);

    // Outgoing user actions.
    void onCurrentScreenChanged(const proto::screen::Screen& screen);
    void onRecordingChanged(bool enable, const QString& file_path);
    void onPowerControl(proto::power::Control::Action action);
    void onSwitchSession(quint32 session_id);
    void onVolumeChanged(int percent);
    void onSendCredentials(const SecureString& username, const SecureString& password);
    void onClipboardEvent(const proto::clipboard::Event& event);
    void onClipboardLocalFileListChanged(const QVector<LocalFileEntry>& files);
    void onClipboardFileDataRequest(int file_index);
    void onMetricsRequest();

    void onMouseEvent(const QPointF& pos, quint32 mask);
    void onMouseFlushTimer();
    void onKeyEvent(quint32 usb_keycode, quint32 flags);
    void onTextEvent(const QString& text);
    void onAutosizeWindow();
    void onTakeScreenshot();
    void onScaleDesktop();
    void onResizeTimer();
    void onScrollTimer();
    void onPasteKeystrokes();
    void onShowHidePanel();
    void onSwitchToFullscreen(bool fullscreen);

private:
    quint32 videoQuality() const;
    bool nativeResolution() const;
    void updateVideoConfig(bool was_native);
    void sendConfig(const proto::control::Config& config);
    void sendCapabilities();
    void sendSessionListRequest();
    void sendMouseEvent(const proto::input::MouseEvent& event);
    void onDesktopConfigChanged(const proto::control::Config& config);
    void readCapabilities(const proto::control::Capabilities& capabilities);
    void readClipboardEvent(const proto::clipboard::Event& event);
    void readCredentialsRequest(const proto::control::CredentialsRequest& credentials_request);
    void readScriptOutput(const proto::tools::ScriptOutput& script_output);
    void readScriptResult(const proto::tools::ScriptResult& script_result);
    ScriptOutputDialog* scriptOutputDialog(qint32 script_id);
    void onCapabilitiesChanged(const proto::control::Capabilities& capabilities);
    void onScreenListChanged(const proto::screen::ScreenList& screen_list);
    void onSessionListChanged(const proto::control::SessionList& sessions);

    proto::control::Config desktop_config_;
    proto::screen::ScreenList screen_list_;

    QHBoxLayout* layout_ = nullptr;
    QScrollArea* scroll_area_ = nullptr;
    DesktopToolBar* toolbar_ = nullptr;
    DesktopWidget* desktop_ = nullptr;
    CredentialPanel* credential_panel_ = nullptr;

    QPointer<TaskManagerWindow> task_manager_;
    QPointer<StatisticsDialog> statistics_dialog_;
    QPointer<ScriptOutputDialog> script_output_dialog_;
    qint32 stopped_script_id_ = -1;
    QList<qint32> requested_scripts_;
    ScopedQPointer<Clipboard> clipboard_;

    QPointer<AudioWorker> audio_worker_;
    QPointer<VideoWorker> video_worker_;
    ClipboardFileTransfer* clipboard_file_transfer_ = nullptr;

    Serializer<proto::input::ClientToHost> outgoing_message_;

    TimePoint start_time_;

    QTimer* resize_timer_ = nullptr;
    QSize screen_size_;
    QTimer* scroll_timer_ = nullptr;
    QPoint scroll_delta_;

    QTimer* mouse_timer_ = nullptr;
    std::optional<proto::input::MouseEvent> pending_mouse_event_;
    qint32 last_pos_x_ = 0;
    qint32 last_pos_y_ = 0;
    quint32 last_mask_ = 0;
    int send_mouse_count_ = 0;
    int drop_mouse_count_ = 0;
    int send_key_count_ = 0;
    int send_text_count_ = 0;
    int read_clipboard_count_ = 0;
    int send_clipboard_count_ = 0;

    bool file_clipboard_supported_ = false;
    bool advanced_video_quality_ = false;

    bool is_minimized_from_full_screen_ = false;
#if defined(Q_OS_MACOS)
    bool is_maximized_before_full_screen_ = false;
#endif // defined(Q_OS_MACOS)
    QRect window_screen_rect_;

    std::optional<QPoint> start_panel_pos_;
    int panel_pos_x_ = 50;

    QPoint wheel_angle_;

    Q_DISABLE_COPY_MOVE(DesktopWindow)
};

#endif // CLIENT_DESKTOP_DESKTOP_DESKTOP_WINDOW_H
