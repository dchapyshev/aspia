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

#include <QByteArray>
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
#include "base/net/address.h"
#include "common/android/about_widget.h"
#include "common/android/button.h"
#include "common/android/combo_box.h"
#include "common/android/controls.h"
#include "common/android/granted_folders.h"
#include "common/android/icon_button.h"
#include "common/android/label.h"
#include "common/android/line_edit.h"
#include "common/android/message_dialog.h"
#include "common/android/scroll_area.h"
#include "common/android/switch.h"
#include "common/android/update_widget.h"
#include "host/database.h"
#include "host/host_storage.h"
#include "host/router_manager.h"
#include "host/settings_util.h"
#include "host/system_settings.h"
#include "host/user_settings.h"
#include "host/android/password_dialog.h"
#include "host/android/user_editor_widget.h"
#include "host/android/users_widget.h"

namespace {

constexpr int kContentMargin = 16;
constexpr int kRowSpacing = 8;
constexpr int kSectionSpacing = 24;
constexpr int kUpdatePublicKeyLength = 64;

//--------------------------------------------------------------------------------------------------
bool isValidUpdateServer(const QString& server)
{
    if (server.isEmpty())
        return true;

    QUrl url(server, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == "https" || url.scheme() == "http");
}

//--------------------------------------------------------------------------------------------------
bool isValidUpdatePublicKey(const QByteArray& hex)
{
    return hex.size() == kUpdatePublicKeyLength && QByteArray::fromHex(hex).toHex() == hex;
}

} // namespace

//--------------------------------------------------------------------------------------------------
SettingsWidget::SettingsWidget(QWidget* parent)
    : QWidget(parent),
      stack_(new QStackedWidget(this)),
      settings_page_(new ScrollArea()),
      about_page_(new AboutWidget()),
      update_page_(new UpdateWidget(kHostUpdatePackage)),
      users_page_(new UsersWidget()),
      editor_page_(new UserEditorWidget()),
      about_button_(new IconButton(":/img/material/info.svg", this)),
      import_button_(new IconButton(":/img/material/download.svg", this)),
      add_user_button_(new IconButton(":/img/material/add_2.svg", this)),
      save_button_(new IconButton(":/img/done.svg", this))
{
    // The sub-page actions live in the app bar; AppBar::setActions() reparents and shows them. Hidden
    // by default so they do not linger in this widget.
    about_button_->hide();
    connect(about_button_, &IconButton::clicked, this, &SettingsWidget::onShowAbout);

    import_button_->hide();
    connect(import_button_, &IconButton::clicked, this, &SettingsWidget::onImport);

    add_user_button_->hide();
    connect(add_user_button_, &IconButton::clicked, this, [this]() { onShowUserEditor(0); });

    save_button_->hide();
    connect(save_button_, &IconButton::clicked, this, [this]() { editor_page_->save(); });

    connect(users_page_, &UsersWidget::sig_editUser, this, &SettingsWidget::onShowUserEditor);

    // A saved user returns to the (reloaded) list.
    connect(editor_page_, &UserEditorWidget::sig_saved, this, &SettingsWidget::onShowUsers);
    connect(editor_page_, &UserEditorWidget::sig_saved, this, &SettingsWidget::sig_usersChanged);

    buildSettings();

    stack_->addWidget(settings_page_);
    stack_->addWidget(about_page_);
    stack_->addWidget(users_page_);
    stack_->addWidget(editor_page_);
    stack_->addWidget(update_page_);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(stack_);
}

//--------------------------------------------------------------------------------------------------
SettingsWidget::~SettingsWidget() = default;

//--------------------------------------------------------------------------------------------------
QList<QWidget*> SettingsWidget::appBarActions() const
{
    if (isEditorPage())
        return { save_button_ };
    if (isUsersPage())
        return { add_user_button_ };
    if (isAboutPage())
        return about_page_->appBarActions();
    if (isUpdatePage())
        return {};
    return { import_button_, about_button_ };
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

    if (!isAboutPage() && !isUsersPage() && !isUpdatePage())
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
    // The button does not take the focus, so a field still being edited is saved here first.
    if (QWidget* widget = focusWidget())
        widget->clearFocus();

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
void SettingsWidget::buildSettings()
{
    QWidget* content = new QWidget(settings_page_);

    QVBoxLayout* layout = new QVBoxLayout(content);
    layout->setContentsMargins(kContentMargin, kContentMargin, kContentMargin, kContentMargin);
    layout->setSpacing(kRowSpacing);

    buildInterfaceSection(layout);
    buildSecuritySection(layout);
    buildRouterSection(layout);
    buildFileTransferSection(layout);
#if !defined(ASPIA_GOOGLE_PLAY)
    buildUpdateSection(layout);
#endif // !defined(ASPIA_GOOGLE_PLAY)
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
    addSectionHeader(layout, tr("Security"));

    Button* manage = new Button(tr("Manage users"), Button::Role::FILLED);
    connect(manage, &Button::clicked, this, &SettingsWidget::onShowUsers);
    layout->addWidget(manage);

    switch (Database::instance().passwordProtectionState())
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
            // The settings storage is not readable; the password controls are omitted.
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void SettingsWidget::buildRouterSection(QVBoxLayout* layout)
{
    addSectionHeader(layout, tr("Router"));

    Database& db = Database::instance();
    const bool enabled = db.isRouterEnabled();

    Switch* enable = new Switch(tr("Enable the use of a router"));
    enable->setChecked(enabled);
    layout->addWidget(enable);

    LineEdit* address = new LineEdit();
    address->setLabel(tr("Address"));
    address->setText(db.routerAddress().toString());
    address->setEnabled(enabled);
    layout->addWidget(address);

    LineEdit* public_key = new LineEdit();
    public_key->setLabel(tr("Public Key"));
    public_key->setText(QString::fromUtf8(db.routerPublicKey().toHex()));
    public_key->setEnabled(enabled);
    layout->addWidget(public_key);

    Label* hint = new Label(tr("A router is required to connect to a computer if there is no direct "
                               "connection (bypass NAT). Aspia does not provide a public router, but "
                               "you can install your own. You can download the router on the "
                               "<a href=\"https://aspia.org\">official website</a>."),
                            Label::Role::CAPTION);
    hint->setWordWrap(true);
    hint->setTextFormat(Qt::RichText);
    hint->setOpenExternalLinks(true);
    layout->addWidget(hint);

    connect(enable, &QCheckBox::toggled, this, [this, address, public_key](bool checked)
    {
        Database::instance().setRouterEnabled(checked);
        address->setEnabled(checked);
        public_key->setEnabled(checked);
        emit sig_routerSettingsChanged();
    });

    // Values are validated and stored on commit. Invalid input is reverted to the stored value: a
    // modal dialog cannot be shown here because the on-screen keyboard is still up, and a translucent
    // top-level surface aborts the process (QOpenGLContext::makeCurrent) while the surface is invalid.
    connect(address, &QLineEdit::editingFinished, this, [this, address]()
    {
        Database& db = Database::instance();

        const Address parsed = Address::fromString(address->text().trimmed(), kDefaultRouterHostTcpPort);

        QSignalBlocker blocker(address);
        if (parsed.isValid())
        {
            db.setRouterAddress(parsed);
            address->setText(parsed.toString());
            emit sig_routerSettingsChanged();
        }
        else
        {
            address->setText(db.routerAddress().toString());
        }
    });

    connect(public_key, &QLineEdit::editingFinished, this, [this, public_key]()
    {
        Database& db = Database::instance();

        const QByteArray key = QByteArray::fromHex(public_key->text().trimmed().toUtf8());

        QSignalBlocker blocker(public_key);
        if (RouterManager::isValidPublicKey(key))
        {
            db.setRouterPublicKey(key);
            public_key->setText(QString::fromUtf8(key.toHex()));
            emit sig_routerSettingsChanged();
        }
        else
        {
            public_key->setText(QString::fromUtf8(db.routerPublicKey().toHex()));
        }
    });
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
void SettingsWidget::buildUpdateSection(QVBoxLayout* layout)
{
    addSectionHeader(layout, tr("Updates"));

    ComboBox* channel = new ComboBox();
    channel->setLabel(tr("Update channel"));
    channel->addItem(tr("Stable"), kStableUpdateChannel);
    channel->addItem(tr("Beta"), kBetaUpdateChannel);
    channel->addItem(tr("Alpha"), kAlphaUpdateChannel);
    channel->setCurrentIndex(qMax(0, channel->findData(SystemSettings().updateChannel())));
    connect(channel, &QComboBox::currentIndexChanged, this, [this, channel](int /* index */)
    {
        SystemSettings settings;
        settings.setUpdateChannel(channel->currentData().toString());
        settings.sync();
        emit sig_updateSettingsChanged();
    });
    layout->addWidget(channel);

    SystemSettings settings;

    LineEdit* server = new LineEdit();
    server->setLabel(tr("Update server"));
    server->setText(settings.updateServer());
    layout->addWidget(server);

    LineEdit* public_key = new LineEdit();
    public_key->setLabel(tr("Public key"));
    public_key->setMaxLength(kUpdatePublicKeyLength);
    public_key->setText(QString::fromLatin1(settings.updatePublicKey().toHex()));
    public_key->setEnabled(!settings.updateServer().isEmpty());
    layout->addWidget(public_key);

    Label* hint = new Label(tr("If the update server is not specified, the default one is used. "
                               "If the public key is not specified, the built-in one is used."),
                            Label::Role::CAPTION);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    connect(server, &QLineEdit::textChanged, public_key, [server, public_key]()
    {
        public_key->setEnabled(!server->text().trimmed().isEmpty());
    });

    connect(server, &QLineEdit::editingFinished, this, [server, public_key]()
    {
        SystemSettings settings;
        const QString value = server->text().trimmed();

        QSignalBlocker blocker(server);
        if (!isValidUpdateServer(value))
        {
            server->setText(settings.updateServer());
            public_key->setEnabled(!settings.updateServer().isEmpty());
            return;
        }

        settings.setUpdateServer(value);
        server->setText(value);

        if (value.isEmpty())
        {
            settings.setUpdatePublicKey(QByteArray());
            public_key->clear();
        }

        settings.sync();
    });

    connect(public_key, &QLineEdit::editingFinished, this, [public_key]()
    {
        SystemSettings settings;
        const QByteArray value = public_key->text().trimmed().toLower().toLatin1();

        QSignalBlocker blocker(public_key);
        if (value.isEmpty() || isValidUpdatePublicKey(value))
        {
            settings.setUpdatePublicKey(QByteArray::fromHex(value));
            settings.sync();
            public_key->setText(QString::fromLatin1(value));
        }
        else
        {
            public_key->setText(QString::fromLatin1(settings.updatePublicKey().toHex()));
        }
    });

    Button* check = new Button(tr("Check for updates"), Button::Role::FILLED);
    connect(check, &Button::clicked, this, &SettingsWidget::onShowUpdate);
    layout->addWidget(check);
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
