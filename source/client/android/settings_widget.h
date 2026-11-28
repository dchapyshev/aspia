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

#ifndef CLIENT_ANDROID_SETTINGS_WIDGET_H
#define CLIENT_ANDROID_SETTINGS_WIDGET_H

#include <QList>
#include <QWidget>

#include <functional>

#include "client/storage/user_settings.h"

class QVBoxLayout;
class QStackedWidget;
class AboutWidget;
class UpdateWidget;
class CredentialsWidget;
class ProfilesWidget;
class MasterPasswordWidget;
class IconButton;
class ScrollArea;

// Settings screen for the Android client: the same preferences as the desktop client, applied
// immediately on change. Backed by the shared Settings storage. The credentials and the about
// screens are hosted as sub-pages reached from the top app bar actions.
class SettingsWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit SettingsWidget(QWidget* parent = nullptr);
    ~SettingsWidget() final;

    // The app bar actions of the page shown: the credentials and the about actions on the
    // settings page, those of the credentials screen on it, none on the about screen.
    QList<QWidget*> appBarActions() const;

    // Steps back one page. Driven by the app bar back button.
    void goBack();

    // Returns to the settings page without animation, used when the tab is left.
    void resetToSettings();

    // Returns true while the editor of a credential, of a profile or of the master password is open.
    bool isEditorPage() const;

public slots:
    // Opens the update page and starts a check on it.
    void onShowUpdate();

signals:
    // Requests the host bar to show |title| with a back button (a sub-page) or the default state.
    void sig_titleChanged(const QString& title, bool back_visible);

    // Emitted when the set returned by appBarActions() changes (a sub-page has actions of its own).
    void sig_appBarActionsChanged();

    void sig_changeDatabaseRequested();

private slots:
    void onCredentialsTitleChanged(const QString& title);
    void onCredentialsActionsChanged();
    void onProfilesTitleChanged(const QString& title);
    void onProfilesActionsChanged();
    void onMasterPasswordChanged();
    void onShowCredentials();
    void onShowProfiles();
    void onShowAbout();
    void onShowMenu();
    void onAddFolder();

private:
    void showMasterPassword();
    bool isCredentialsPage() const;
    bool isProfilesPage() const;
    bool isAboutPage() const;
    bool isUpdatePage() const;
    bool isMasterPasswordPage() const;

    void buildSettings();
    void addSectionHeader(QVBoxLayout* layout, const QString& text);
    void addBoolSetting(QVBoxLayout* layout, const QString& text, bool value,
                        const std::function<void(bool)>& on_changed);
    void buildInterfaceSection(QVBoxLayout* layout);
    void buildSecuritySection(QVBoxLayout* layout);
    void buildProfilesSection(QVBoxLayout* layout);
    void buildFileTransferSection(QVBoxLayout* layout);
    void buildUpdateSection(QVBoxLayout* layout);

    // Enables or disables biometric unlock, returning whether the requested state was reached so the
    // caller can revert the switch on cancellation or failure.
    bool setBiometricEnabled(bool enable);

    void removeFolder(const QString& path, const QString& uri);

    QStackedWidget* stack_ = nullptr;
    ScrollArea* settings_page_ = nullptr;
    CredentialsWidget* credentials_page_ = nullptr;
    ProfilesWidget* profiles_page_ = nullptr;
    AboutWidget* about_page_ = nullptr;
    UpdateWidget* update_page_ = nullptr;
    MasterPasswordWidget* master_password_page_ = nullptr;
    IconButton* button_credentials_ = nullptr;
    IconButton* button_overflow_ = nullptr;

    UserSettings settings_;

    Q_DISABLE_COPY_MOVE(SettingsWidget)
};

#endif // CLIENT_ANDROID_SETTINGS_WIDGET_H
