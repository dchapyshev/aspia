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

#ifndef CLIENT_ANDROID_MAIN_WINDOW_H
#define CLIENT_ANDROID_MAIN_WINDOW_H

#include <QPointer>

#include "base/update/update_info.h"
#include "client/android/unlock_widget.h"

namespace proto::peer {
enum SessionType : int;
} // namespace proto::peer

class AppBar;
class AuthorizationWindow;
class BottomNavigationBar;
class ChatWindow;
class DesktopWindow;
class FileTransferWindow;
class LocalWidget;
class RemoteWidget;
class QDialog;
class QStackedWidget;

// Top-level application window for the Android client: a top app bar, a content area switched by
// the bottom navigation bar between the address book, the router and the settings sections.
class AndroidMainWindow final : public QWidget
{
    Q_OBJECT

public:
    explicit AndroidMainWindow(QWidget* parent = nullptr);
    ~AndroidMainWindow() final;

protected:
    // QObject implementation.
    bool eventFilter(QObject* watched, QEvent* event) final;

private slots:
    void onSectionChanged(int index);
    void onKeyboardActiveChanged(bool active);
    void onRouterActionsChanged();
    void onLocalActionsChanged();
    void onLocalTitleChanged(const QString& title, bool back_visible);
    void onRouterTitleChanged(const QString& title, bool back_visible);
    void onRemoteTitleChanged(const QString& title, bool back_visible);
    void onSettingsTitleChanged(const QString& title, bool back_visible);
    void onSettingsActionsChanged();
    void onSearchModeChanged(bool active);
    void onSearchTextChanged(const QString& text);
    void onBackClicked();
    void onConnectHost(qint64 entry_id, proto::peer::SessionType session_type);
    void onConnectRouterHost(const HostConfig& host, proto::peer::SessionType session_type);
    void onDesktopClosed();
    void onFileTransferClosed();
    void onChatClosed();
    void onAuthorizationAccepted();
    void onAuthorizationClosed();
    void onTwoFactorRequired();
    void onRouterKeyChanged(const QString& address);

    // Tracks foreground/background transitions to re-lock the app after it has been in the background
    // longer than the timeout.
    void onApplicationStateChanged(Qt::ApplicationState state);

private:
    // When the screen frees up, the question still waiting is asked again unless it was dismissed.
    void showNextTwoFactorPrompt();

    // After the first unlock reloads the content that depends on the data cryptor, after the next ones
    // asks the question of the router that waited for the unlock. The update that waited is offered
    // after any of them.
    void onUnlocked();

    // Asks whether to install |update_info| and opens the update page on agreement. A check that ends
    // while the lock screen is up leaves the question until the unlock.
    void showUpdatePrompt(const UpdateInfo& update_info);
    void showRouterKeyPrompt(const QString& address);

    void lock(UnlockWidget::BiometricPrompt biometric_prompt);

    // Returns true while the section on the screen shows an editor.
    bool isEditorOpen() const;

    // Routes a connection request to the matching session window. Only a single session is supported
    // at a time.
    void openSession(HostConfig host, proto::peer::SessionType session_type);

    // Opens the session once the credentials are known. |credentials_saved| is as for openDesktop().
    void startSession(const HostConfig& host, proto::peer::SessionType session_type,
                      bool credentials_saved);

    void saveHostCredentials(const HostConfig& host, qint64 credential_id);

    void openDesktop(const HostConfig& host, bool credentials_saved);
    void openFileTransfer(const HostConfig& host, bool credentials_saved);
    void openChat(const HostConfig& host, bool credentials_saved);

    // Returns the dialog, sheet or menu on top of the window, or nullptr when none is shown.
    QWidget* visibleOverlay() const;

    QStackedWidget* stack_root_ = nullptr;
    QWidget* shell_ = nullptr;
    AppBar* app_bar_ = nullptr;
    QStackedWidget* stack_content_ = nullptr;
    BottomNavigationBar* nav_bar_ = nullptr;
    DesktopWindow* desktop_ = nullptr;
    FileTransferWindow* file_transfer_ = nullptr;
    ChatWindow* chat_ = nullptr;
    AuthorizationWindow* authorization_ = nullptr;
    UnlockWidget* unlock_widget_ = nullptr;

    QPointer<QDialog> two_factor_dialog_;
    bool two_factor_dismissed_ = false;

    // When the app went to the background (invalid while in the foreground).
    TimePoint background_since_;

    // An offered update that arrived while the lock screen was up, and whether the first unlock has
    // happened already.
    UpdateInfo pending_update_;
    QString pending_router_key_address_;
    bool unlocked_ = false;

    // The last press of the system Back that came to this window, see eventFilter().
    enum class BackPress { NONE, TAKEN, PASSED };
    BackPress back_press_ = BackPress::NONE;

    Q_DISABLE_COPY_MOVE(AndroidMainWindow)
};

#endif // CLIENT_ANDROID_MAIN_WINDOW_H
