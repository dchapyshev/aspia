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

#ifndef CLIENT_DESKTOP_DESKTOP_DESKTOP_TOOLBAR_H
#define CLIENT_DESKTOP_DESKTOP_DESKTOP_TOOLBAR_H

#include <QFrame>

#include <memory>

#include "base/scoped_qpointer.h"
#include "client/desktop/tab.h"
#include "proto/desktop_power.h"

class QLabel;
class QSlider;

namespace Ui {
class DesktopToolBar;
} // namespace Ui

namespace proto::control {
class SessionList;
} // namespace proto::control

namespace proto::peer {
enum SessionType : int;
} // namespace proto::peer

namespace proto::screen {
class Screen;
class ScreenList;
} // namespace proto::screen

namespace proto::tools {
class ToolList;
} // namespace proto::tools

enum class HostOs;

class DesktopToolBar final : public QFrame
{
    Q_OBJECT

public:
    explicit DesktopToolBar(QWidget* parent);
    ~DesktopToolBar() final;

    void enableScreenSelect(bool enable);
    void enablePowerControl(bool enable);
    void enableTextChat(bool enable);
    void enableTerminal(bool enable);
    void enableSystemInfo(bool enable);
    void enableTaskManager(bool enable);
    void enableCtrlAltDelFeature(bool enable);
    void enableRebootInSafeMode(bool enable);
    void enableWaitForHost(bool enable);
    void enablePasteAsKeystrokesFeature(bool enable);

    void setScreenList(const proto::screen::ScreenList& screen_list);
    void setSessionList(const proto::control::SessionList& session_list);
    void setToolList(const proto::tools::ToolList& tool_list);
    QString scriptName(qint32 script_id) const;
    void startRecording(bool enable);
    static QString qualityName(quint32 quality);
    void setVideoQuality(quint32 quality, bool advanced);
    void setSendKeyCombinations(bool enable);
    void setVolume(int percent);
    void setHostOs(HostOs os);
    void resetFullscreenButton();

    // Switches the toolbar between floating mode (used in a top-level desktop window) and tabbed
    // mode (used when the session is embedded in MainWindow's tab widget). In tabbed mode the
    // floating panel stays hidden and never reacts to hover; the actions remain valid and are
    // exposed via tabActionGroups() so MainWindow can host them on the global toolbar/menus.
    void setTabbedMode(bool tabbed);

    // Returns the actions exposed to MainWindow when the session is embedded in a tab. Excludes
    // toolbar-only items (Pin), top-level-window-only items (Autosize, Minimize, Close) and the
    // dropdown holder (Menu). Items meant to live only inside menus carry Tab::kMenuOnlyProperty.
    QList<QPair<Tab::ActionRole, QList<QAction*>>> tabActionGroups() const;

    // Persistent toolbar state (scale, autoscroll, pin, wait-for-host) packed for storage as part
    // of the owning Tab's state.
    QVariantMap saveState() const;
    void restoreState(const QVariantMap& state);

    int scale() const { return scale_; }
    bool pixelPerfect() const;
    bool autoScrolling() const;
    bool isPanelHidden() const;
    bool isPanelPinned() const;

signals:
    void sig_pasteAsKeystrokes();
    void sig_keyCombination(QKeyCombination key_secuence);
    void sig_sendKeyCombinationsChanged(bool enable);
    void sig_volumeChanged(int percent);
    void sig_switchToFullscreen(bool fullscreen);
    void sig_switchToAutosize();
    void sig_screenSelected(const proto::screen::Screen& screen);
    void sig_scaleChanged();
    void sig_qualityChanged(quint32 quality);
    void sig_takeScreenshot();
    void sig_startSession(proto::peer::SessionType session_type);
    void sig_powerControl(proto::power::Control_Action action, bool wait);
    void sig_startTaskManager();
    void sig_executeTool(qint32 tool_id);
    void sig_executeScript(qint32 script_id);
    void sig_startStatistics();
    void sig_minimizeSession();
    void sig_closeSession();
    void sig_showHidePanel();
    void sig_recordingStateChanged(bool enable);
    void sig_switchSession(quint32 session_id);
    void sig_actionsChanged();

protected:
    // QFrame implementation.
    void enterEvent(QEnterEvent* event) final;
    void leaveEvent(QEvent* event) final;

private slots:
    void onHideTimer();
    void onFullscreenButton(bool checked);
    void onAutosizeButton();
    void onCtrlAltDel();
    void onPowerControl(QAction* action);
    void onChangeResolutionAction(QAction* action);
    void onChangeScreenAction(QAction* action);
    void onSwitchSessionAction(QAction* action);
    void onKeyCombinationAction(QAction* action);
    void onVolumeMenuShow();
    void onVolumeChanged(int percent);
    void onMenuShow();
    void onMenuHide();

private:
    void createAdditionalMenu();
    void createQualityMenu();
    void createVolumeMenu();
    void showFullScreenButtons(bool show);
    void updateScaleMenu();
    void updateSize();
    void updateKeyCombinationsVisibility();
    void updateVolumeLevel();
    void delayedHide();
    QString formatSessionText(int index, const QString& user_name, bool is_console) const;

    std::unique_ptr<Ui::DesktopToolBar> ui;
    bool is_recording_started_ = false;

    QSize current_resolution_;
    qint64 current_screen_id_ = -1;
    int screen_count_ = 0;

    ScopedQPointer<QMenu> power_menu_;
    ScopedQPointer<QMenu> tools_menu_;
    QMenu* additional_menu_ = nullptr;

    QList<QAction*> screen_actions_;
    QActionGroup* screens_group_ = nullptr;

    QMenu* resolutions_menu_ = nullptr;
    QActionGroup* resolutions_group_ = nullptr;

    QMenu* scale_menu_ = nullptr;
    QActionGroup* scale_group_ = nullptr;
    QAction* pixel_perfect_ = nullptr;

    QMenu* quality_menu_ = nullptr;
    QActionGroup* quality_group_ = nullptr;

    QMenu* sessions_menu_ = nullptr;
    QActionGroup* sessions_group_ = nullptr;
    QList<QAction*> sessions_actions_;

    QMenu* key_combinations_menu_ = nullptr;

    QMenu* volume_menu_ = nullptr;
    QSlider* volume_slider_ = nullptr;
    QLabel* volume_label_ = nullptr;
    int volume_ = 0;

    QTimer* hide_timer_ = nullptr;

    bool allow_hide_ = true;
    bool leaved_ = true;
    bool is_tabbed_ = false;
    bool wait_for_host_ = true;
    bool wait_for_host_enabled_ = true;

    qint64 scale_ = -1;

    Q_DISABLE_COPY_MOVE(DesktopToolBar)
};

#endif // CLIENT_DESKTOP_DESKTOP_DESKTOP_TOOLBAR_H
