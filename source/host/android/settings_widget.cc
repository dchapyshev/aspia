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

#include "host/android/settings_widget.h"

#include <QFileDialog>
#include <QHBoxLayout>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <optional>

#include "base/build_config.h"
#include "base/crypto/secure_string.h"
#include "base/gui_application.h"
#include "base/version_constants.h"
#include "common/android/about_widget.h"
#include "common/android/button.h"
#include "common/android/combo_box.h"
#include "common/android/controls.h"
#include "common/android/granted_folders.h"
#include "common/android/icon_button.h"
#include "common/android/label.h"
#include "common/android/menu.h"
#include "common/android/message_dialog.h"
#include "common/android/scroll_area.h"
#include "common/android/update_widget.h"
#include "host/database.h"
#include "host/host_storage.h"
#include "host/settings_util.h"
#include "host/system_settings.h"
#include "host/user_settings.h"
#include "host/android/password_dialog.h"
#include "host/android/router_settings_widget.h"
#include "host/android/update_settings_widget.h"
#include "host/android/user_editor_widget.h"
#include "host/android/users_widget.h"

namespace {

constexpr int kContentMargin = 16;
constexpr int kRowSpacing = 8;
constexpr int kSectionSpacing = 24;

} // namespace

//--------------------------------------------------------------------------------------------------
SettingsWidget::SettingsWidget(QWidget* parent)
    : QWidget(parent),
      stack_(new QStackedWidget(this)),
      settings_page_(new ScrollArea()),
      about_page_(new AboutWidget()),
      update_page_(new UpdateWidget(kHostUpdatePackage)),
      update_settings_page_(new UpdateSettingsWidget()),
      router_settings_page_(new RouterSettingsWidget()),
      users_page_(new UsersWidget()),
      editor_page_(new UserEditorWidget()),
      menu_button_(new IconButton(":/img/material/more_vert.svg", this)),
      add_user_button_(new IconButton(":/img/material/add_2.svg", this)),
      save_button_(new IconButton(":/img/done.svg", this))
{
    // The sub-page actions live in the app bar; AppBar::setActions() reparents and shows them. Hidden
    // by default so they do not linger in this widget.
    menu_button_->hide();
    connect(menu_button_, &IconButton::clicked, this, &SettingsWidget::onShowMenu);

    add_user_button_->hide();
    connect(add_user_button_, &IconButton::clicked, this, [this]() { onShowUserEditor(0); });

    save_button_->hide();
    connect(save_button_, &IconButton::clicked, this, [this]()
    {
        if (isEditorPage())
            editor_page_->save();
        else if (isRouterSettingsPage())
            router_settings_page_->save();
        else
            update_settings_page_->save();
    });

    connect(users_page_, &UsersWidget::sig_editUser, this, &SettingsWidget::onShowUserEditor);

    // A saved user returns to the (reloaded) list.
    connect(editor_page_, &UserEditorWidget::sig_saved, this, &SettingsWidget::onShowUsers);
    connect(editor_page_, &UserEditorWidget::sig_saved, this, &SettingsWidget::sig_usersChanged);

    connect(router_settings_page_, &RouterSettingsWidget::sig_saved,
            this, &SettingsWidget::sig_routerSettingsChanged);
    connect(router_settings_page_, &RouterSettingsWidget::sig_saved, this, &SettingsWidget::goBack);

    connect(update_settings_page_, &UpdateSettingsWidget::sig_saved, this, &SettingsWidget::goBack);
    connect(update_settings_page_, &UpdateSettingsWidget::sig_channelChanged,
            this, &SettingsWidget::sig_updateSettingsChanged);
    connect(update_settings_page_, &UpdateSettingsWidget::sig_checkRequested,
            this, &SettingsWidget::onShowUpdate);

    buildSettings();

    stack_->addWidget(settings_page_);
    stack_->addWidget(about_page_);
    stack_->addWidget(users_page_);
    stack_->addWidget(editor_page_);
    stack_->addWidget(update_page_);
    stack_->addWidget(update_settings_page_);
    stack_->addWidget(router_settings_page_);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(stack_);
}

//--------------------------------------------------------------------------------------------------
SettingsWidget::~SettingsWidget() = default;

//--------------------------------------------------------------------------------------------------
QList<QWidget*> SettingsWidget::appBarActions() const
{
    if (isEditorPage() || isUpdateSettingsPage() || isRouterSettingsPage())
        return { save_button_ };
    if (isUsersPage())
        return { add_user_button_ };
    if (isAboutPage())
        return about_page_->appBarActions();
    if (isUpdatePage())
        return {};
    return { menu_button_ };
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::goBack()
{
    // The user editor is opened from the user list, so it returns there rather than to the settings.
    if (isEditorPage())
    {
        onShowUsers();
        return;
    }

    if (isUpdatePage())
    {
        onShowUpdateSettings();
        return;
    }

    if (!isAboutPage() && !isUsersPage() && !isUpdateSettingsPage() && !isRouterSettingsPage())
        return;

    stack_->setCurrentWidget(settings_page_);
    emit sig_titleChanged(QString(), false);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::resetToSettings()
{
    stack_->setCurrentWidget(settings_page_);
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onShowAbout()
{
    stack_->setCurrentWidget(about_page_);
    emit sig_titleChanged(tr("About"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onShowUsers()
{
    users_page_->reload();
    stack_->setCurrentWidget(users_page_);
    emit sig_titleChanged(tr("Users"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onShowUserEditor(qint64 entry_id)
{
    editor_page_->load(entry_id);
    stack_->setCurrentWidget(editor_page_);
    emit sig_titleChanged(editor_page_->isEditing() ? tr("Edit User") : tr("Add User"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onShowUpdate()
{
    QVersionNumber maximum_version;
    if (Database::instance().isRouterEnabled())
    {
        maximum_version = HostStorage().routerVersion();
        if (maximum_version.isNull())
            maximum_version = kCurrentVersion;
    }

    SystemSettings settings;
    update_page_->setMaximumVersion(maximum_version);
    update_page_->check(settings.updateServer(), settings.updatePublicKey(), settings.updateChannel());

    stack_->setCurrentWidget(update_page_);
    emit sig_titleChanged(tr("Update"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onShowUpdateSettings()
{
    update_settings_page_->load();
    stack_->setCurrentWidget(update_settings_page_);
    emit sig_titleChanged(tr("Updates"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onShowRouterSettings()
{
    router_settings_page_->load();
    stack_->setCurrentWidget(router_settings_page_);
    emit sig_titleChanged(tr("Router"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onShowMenu()
{
    QList<std::function<void()>> actions;
    Menu* menu = new Menu(this);

    menu->addItem(tr("About"), ":/img/material/info.svg");
    actions.append([this]() { onShowAbout(); });

    menu->addItem(tr("Router"), ":/img/material/storage.svg");
    actions.append([this]() { onShowRouterSettings(); });

    menu->addItem(tr("Users"), ":/img/material/group.svg");
    actions.append([this]() { onShowUsers(); });

#if !defined(ASPIA_GOOGLE_PLAY)
    menu->addItem(tr("Updates"), ":/img/material/refresh.svg");
    actions.append([this]() { onShowUpdateSettings(); });
#endif // !defined(ASPIA_GOOGLE_PLAY)

    menu->addItem(tr("Import"), ":/img/material/download.svg");
    actions.append([this]() { onImport(); });

    connect(menu, &Menu::sig_triggered, this, [actions](int index)
    {
        if (index >= 0 && index < actions.size())
            actions[index]();
    });

    menu->popup(QRect(menu_button_->mapToGlobal(QPoint(0, 0)), menu_button_->size()));
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onEnableProtection()
{
    std::optional<SecureString> password = PasswordDialog::create(this);
    if (!password)
        return;

    if (!Database::instance().setPassword(*password))
    {
        MessageDialog::info(this, tr("Error"), tr("An error occurred while processing the password."));
        return;
    }

    buildSettings();
    emit sig_passwordProtectionChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onChangePassword()
{
    // Confirm the current password before setting a new one.
    if (!PasswordDialog::verify(this))
        return;

    std::optional<SecureString> password = PasswordDialog::create(this);
    if (!password)
        return;

    if (!Database::instance().setPassword(*password))
    {
        MessageDialog::info(this, tr("Error"), tr("An error occurred while processing the password."));
        return;
    }

    buildSettings();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onDisableProtection()
{
    if (!PasswordDialog::verify(this))
        return;

    Database::instance().clearPassword();
    buildSettings();
    emit sig_passwordProtectionChanged();
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onImport()
{
    QString path = QFileDialog::getOpenFileName(
        this, tr("Import"), QString(), tr("JSON files (*.json)"));
    if (path.isEmpty())
        return;

    // SettingsUtil shows its own confirmation and result dialogs; refresh the UI on success.
    if (SettingsUtil::importFromFile(path, false, this))
    {
        buildSettings();
        users_page_->reload();
        emit sig_routerSettingsChanged();
    }
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::onAddFolder()
{
    const QUrl url = QFileDialog::getExistingDirectoryUrl(this, tr("Add folder"));
    if (url.isEmpty())
        return;

    if (!GrantedFolders::add(url.toString(QUrl::FullyEncoded)))
    {
        MessageDialog::info(this, tr("File Transfer"),
            tr("This folder cannot be added. Choose a folder in the internal storage or on the SD card."));
        return;
    }

    buildSettings();
}

//--------------------------------------------------------------------------------------------------
bool SettingsWidget::isAboutPage() const
{
    return stack_->currentWidget() == about_page_;
}

//--------------------------------------------------------------------------------------------------
bool SettingsWidget::isUsersPage() const
{
    return stack_->currentWidget() == users_page_;
}

//--------------------------------------------------------------------------------------------------
bool SettingsWidget::isEditorPage() const
{
    return stack_->currentWidget() == editor_page_;
}

//--------------------------------------------------------------------------------------------------
bool SettingsWidget::isUpdatePage() const
{
    return stack_->currentWidget() == update_page_;
}

//--------------------------------------------------------------------------------------------------
bool SettingsWidget::isUpdateSettingsPage() const
{
    return stack_->currentWidget() == update_settings_page_;
}

//--------------------------------------------------------------------------------------------------
bool SettingsWidget::isRouterSettingsPage() const
{
    return stack_->currentWidget() == router_settings_page_;
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::buildSettings()
{
    QWidget* content = new QWidget(settings_page_);

    QVBoxLayout* layout = new QVBoxLayout(content);
    layout->setContentsMargins(kContentMargin, kContentMargin, kContentMargin, kContentMargin);
    layout->setSpacing(kRowSpacing);

    buildInterfaceSection(layout);
    buildSecuritySection(layout);
    buildFileTransferSection(layout);
    layout->addStretch();

    // setWidget() deletes the previously set content widget.
    settings_page_->setWidget(content);
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::addSectionHeader(QVBoxLayout* layout, const QString& text)
{
    if (layout->count() > 0)
        layout->addSpacing(kSectionSpacing);

    layout->addWidget(new Label(text, Label::Role::CAPTION));
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::buildInterfaceSection(QVBoxLayout* layout)
{
    addSectionHeader(layout, tr("Interface"));

    UserSettings settings;

    ComboBox* theme = new ComboBox();
    theme->setLabel(tr("Theme"));
    for (const QString& id : GuiApplication::instance()->availableThemes())
        theme->addItem(GuiApplication::themeName(id), id);
    theme->setCurrentIndex(qMax(0, theme->findData(settings.theme())));
    connect(theme, &QComboBox::currentIndexChanged, this, [theme](int /* index */)
    {
        const QString id = theme->currentData().toString();
        UserSettings().setTheme(id);
        GuiApplication::instance()->setTheme(id);
    });
    layout->addWidget(theme);
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::buildSecuritySection(QVBoxLayout* layout)
{
    const Database::PasswordProtection state = Database::instance().passwordProtectionState();

    // The settings storage is not readable; the password controls are omitted.
    if (state == Database::PasswordProtection::UNAVAILABLE)
        return;

    addSectionHeader(layout, tr("Security"));

    switch (state)
    {
        case Database::PasswordProtection::ENABLED:
        {
            Button* change = new Button(tr("Change password"), Button::Role::FILLED);
            connect(change, &Button::clicked, this, &SettingsWidget::onChangePassword);
            layout->addWidget(change);

            Button* disable = new Button(tr("Disable password protection"), Button::Role::TEXT);
            disable->setAccentColor(Controls::errorColor());
            connect(disable, &Button::clicked, this, &SettingsWidget::onDisableProtection);
            layout->addWidget(disable);
        }
        break;

        case Database::PasswordProtection::DISABLED:
        {
            Button* enable = new Button(tr("Enable password protection"), Button::Role::FILLED);
            connect(enable, &Button::clicked, this, &SettingsWidget::onEnableProtection);
            layout->addWidget(enable);
        }
        break;

        case Database::PasswordProtection::UNAVAILABLE:
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::buildFileTransferSection(QVBoxLayout* layout)
{
    addSectionHeader(layout, tr("File Transfer"));

    const QList<GrantedFolders::Folder> folders = GrantedFolders::list();
    for (const GrantedFolders::Folder& folder : folders)
    {
        Label* path = new Label(folder.path);
        path->setWordWrap(true);

        IconButton* remove = new IconButton(":/img/material/delete.svg");
        connect(remove, &IconButton::clicked, this, [this, folder]()
        {
            removeFolder(folder.path, folder.uri);
        });

        QHBoxLayout* row = new QHBoxLayout();
        row->addWidget(path, 1);
        row->addWidget(remove);
        layout->addLayout(row);
    }

    Button* add = new Button(tr("Add folder"), Button::Role::FILLED);
    connect(add, &Button::clicked, this, &SettingsWidget::onAddFolder);
    layout->addWidget(add);

    Label* hint = new Label(tr("Files can be transferred only in the folders added here."),
                            Label::Role::CAPTION);
    hint->setWordWrap(true);
    layout->addWidget(hint);
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::removeFolder(const QString& path, const QString& uri)
{
    if (!MessageDialog::confirm(this, tr("File Transfer"),
            tr("Remove the folder %1 from file transfer?").arg(path), tr("Remove")))
    {
        return;
    }

    GrantedFolders::remove(uri);
    buildSettings();
}
