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

#include "client/desktop/management/local_host_dialog.h"

#include <QAbstractButton>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QTimer>

#include <algorithm>

#include "base/build_config.h"
#include "base/logging.h"
#include "base/net/address.h"
#include "base/peer/host_id.h"
#include "base/peer/user.h"
#include "client/config.h"
#include "client/desktop/management/group_combo_box.h"
#include "client/desktop/management/ui_local_host_dialog.h"
#include "client/router/router_controller.h"
#include "client/storage/local_group_store.h"
#include "client/storage/local_host_store.h"
#include "client/storage/user_settings.h"
#include "common/desktop/msg_box.h"
#include "common/desktop/password_edit.h"

namespace {

constexpr int kMinNameLength = 1;

} // namespace

//--------------------------------------------------------------------------------------------------
LocalHostDialog::LocalHostDialog(qint64 entry_id, qint64 group_id, QWidget* parent)
    : QDialog(parent),
      ui(std::make_unique<Ui::LocalHostDialog>()),
      entry_id_(entry_id),
      group_id_(group_id)
{
    LOG(INFO) << "Ctor";

    ui->setupUi(this);

    UserSettings settings;
    restoreGeometry(settings.dialogGeometry(objectName()));

    setWindowTitle(entry_id_ != -1 ? tr("Edit Host") : tr("Add Host"));

    ui->edit_name->setMaxLength(LocalHostConfig::kMaxNameLength);
    ui->edit_username->setMaxLength(static_cast<int>(User::kMaxUserNameLength));
    ui->edit_password->setShowPasswordButtonVisible(true);
    ui->edit_comment->setMaxLength(LocalHostConfig::kMaxCommentLength);
    connect(&RouterController::instance(), &RouterController::sig_localHostsChanged,
            this, &LocalHostDialog::onLocalHostsChanged);
    connect(ui->checkbox_saved_credentials, &QCheckBox::toggled, this, &LocalHostDialog::onSavedCredentialsToggled);
    connect(ui->edit_address, &QLineEdit::textEdited, this, [this](const QString& text)
    {
        QLineEdit* edit_name = ui->edit_name;
        if (entry_id_ == -1 && (!edit_name->isModified() || edit_name->text().isEmpty()))
            edit_name->setText(text);
    });
    connect(ui->button_box, &QDialogButtonBox::clicked, this, &LocalHostDialog::onButtonBoxClicked);

    int label_width = 0;
    for (const QLabel* label : { ui->label_group, ui->label_name, ui->label_address,
                                 ui->label_username, ui->label_password, ui->label_credential,
                                 ui->label_profile })
    {
        label_width = std::max(label_width, label->sizeHint().width());
    }

    ui->gridLayout->setColumnMinimumWidth(0, label_width);

    onSavedCredentialsToggled(ui->checkbox_saved_credentials->isChecked());

    ui->edit_address->setFocus();

    QTimer::singleShot(MilliSeconds::zero(), this, &LocalHostDialog::onLoadData);
}

//--------------------------------------------------------------------------------------------------
LocalHostDialog::~LocalHostDialog()
{
    LOG(INFO) << "Dtor";

    UserSettings settings;
    settings.setDialogGeometry(objectName(), saveGeometry());
}

//--------------------------------------------------------------------------------------------------
void LocalHostDialog::onLocalHostsChanged()
{
    if (entry_id_ == -1 || isHidden())
        return;

    LocalHostConfig record;
    const Database::FindResult found = LocalHostStore().find(entry_id_, &record);

    if (found != Database::FindResult::FOUND || record.modifyTime() == modify_time_)
        return;

    if (!loadGroups() || !loadHost())
        reject();
}

//--------------------------------------------------------------------------------------------------
void LocalHostDialog::onSavedCredentialsToggled(bool checked)
{
    if (checked && ui->edit_username->text().isEmpty() != ui->edit_password->password().isEmpty())
    {
        ui->edit_username->clear();
        ui->edit_password->clear();
    }

    ui->label_username->setVisible(!checked);
    ui->edit_username->setVisible(!checked);
    ui->label_password->setVisible(!checked);
    ui->edit_password->setVisible(!checked);
    ui->label_credential->setVisible(checked);
    ui->combo_credential->setVisible(checked);
}

//--------------------------------------------------------------------------------------------------
void LocalHostDialog::onButtonBoxClicked(QAbstractButton* button)
{
    if (ui->button_box->standardButton(button) != QDialogButtonBox::Ok)
    {
        reject();
        return;
    }

    QString name = ui->edit_name->text();
    if (name.length() < kMinNameLength)
    {
        MsgBox::warning(this, tr("Name cannot be empty."));
        ui->edit_name->setFocus();
        return;
    }

    if (name.length() > LocalHostConfig::kMaxNameLength)
    {
        MsgBox::warning(this,
            tr("Too long name. The maximum length of the name is %n characters.",
               "", LocalHostConfig::kMaxNameLength));
        ui->edit_name->setFocus();
        ui->edit_name->selectAll();
        return;
    }

    const QString address = ui->edit_address->text();

    if (!isHostId(address) && !Address::fromString(address, kDefaultHostTcpPort).isValid())
    {
        MsgBox::warning(this, tr("An invalid host address was entered."));
        ui->edit_address->setFocus();
        ui->edit_address->selectAll();
        return;
    }

    const QString username = ui->edit_username->text();
    const SecureString password = ui->edit_password->password();

    if (!username.isEmpty() && !User::isValidUserName(username))
    {
        MsgBox::warning(this,
            tr("The user name can not be empty and can contain only"
               " alphabet characters, numbers and \"_\", \"-\", \".\" characters."));
        ui->edit_username->setFocus();
        ui->edit_username->selectAll();
        return;
    }

    if (username.isEmpty() != password.isEmpty())
    {
        MsgBox::warning(this, tr("Enter both the user name and the password, or leave both empty."));
        return;
    }

    QString comment = ui->edit_comment->toPlainText();
    if (comment.length() > LocalHostConfig::kMaxCommentLength)
    {
        MsgBox::warning(this,
            tr("Too long comment. The maximum length of the comment is %n characters.",
               "", LocalHostConfig::kMaxCommentLength));
        ui->edit_comment->setFocus();
        ui->edit_comment->selectAll();
        return;
    }

    qint64 group_id = ui->combo_group->currentGroupId();

    LocalHostStore store;

    QList<LocalHostConfig> hosts;
    if (store.list(group_id, &hosts) == Database::ReadResult::FAILED)
    {
        LOG(ERROR) << "Unable to read the hosts of the selected group";
        MsgBox::warning(this, tr("Failed to read data from the local database."));
        return;
    }

    for (const LocalHostConfig& existing : std::as_const(hosts))
    {
        if (existing.id() != entry_id_ && existing.name() == name)
        {
            MsgBox::warning(this,
                tr("A host with this name already exists in the selected group."));
            ui->edit_name->setFocus();
            return;
        }
    }

    LocalHostConfig host;
    host.setId(entry_id_);
    host.setGroupId(group_id);
    host.setName(ui->edit_name->text());
    host.setAddress(address);
    host.setCredentialId(
        ui->checkbox_saved_credentials->isChecked() ? ui->combo_credential->currentData().toLongLong() : 0);
    host.setUsername(username);
    host.setPassword(password);
    host.setProfileId(ui->combo_profile->currentProfileId());
    host.setComment(ui->edit_comment->toPlainText());

    if (entry_id_ == -1)
    {
        if (!store.add(host))
        {
            MsgBox::warning(this, tr("Unable to add host"));
            LOG(INFO) << "Unable to add host to database";
            return;
        }
        entry_id_ = host.id();
    }
    else
    {
        if (!store.modify(host))
        {
            MsgBox::warning(this, tr("Unable to modify host"));
            LOG(INFO) << "Unable to modify host in database";
            return;
        }
    }

    RouterController::startSyncRecordExchange();
    accept();
}

//--------------------------------------------------------------------------------------------------
void LocalHostDialog::onLoadData()
{
    connect(ui->combo_credential, &CredentialComboBox::sig_reloaded, this, [this]()
    {
        if (ui->combo_credential->currentIndex() < 0)
        {
            ui->checkbox_saved_credentials->setChecked(false);
            ui->combo_credential->setCurrentIndex(0);
        }

        ui->checkbox_saved_credentials->setEnabled(ui->combo_credential->count() > 0);
    });

    ui->combo_credential->setUnreadableShown(true);

    if (!ui->combo_credential->onReload())
    {
        MsgBox::warning(this, tr("Failed to read the list of credentials."));
        reject();
        return;
    }

    if (!ui->combo_profile->onReload())
    {
        MsgBox::warning(this, tr("Failed to read the list of profiles."));
        reject();
        return;
    }

    if (!loadGroups() || !loadHost())
        reject();
}

//--------------------------------------------------------------------------------------------------
bool LocalHostDialog::loadGroups()
{
    QList<LocalGroupConfig> all_groups;
    if (!LocalGroupStore().all(&all_groups))
    {
        LOG(ERROR) << "Unable to read the list of groups";
        MsgBox::warning(this, tr("Failed to read the list of groups."));
        return false;
    }

    QList<GroupComboBox::Entry> group_entries;
    group_entries.reserve(all_groups.size());

    for (const LocalGroupConfig& group : std::as_const(all_groups))
    {
        GroupComboBox::Entry& entry = group_entries.emplaceBack();
        entry.id = group.id();
        entry.parent_id = group.parentId();
        entry.name = group.name();
    }

    ui->combo_group->loadGroups(tr("Personal"), QIcon(":/img/folder.svg"), group_entries);
    return true;
}

//--------------------------------------------------------------------------------------------------
bool LocalHostDialog::loadHost()
{
    Database::FindResult host_found = Database::FindResult::NOT_FOUND;

    if (entry_id_ != -1)
    {
        LocalHostConfig host;
        host_found = LocalHostStore().find(entry_id_, &host);

        if (host_found == Database::FindResult::NOT_FOUND || host_found == Database::FindResult::FAILED)
        {
            LOG(ERROR) << "Unable to find host with id" << entry_id_;
            MsgBox::warning(this, tr("Failed to retrieve host information from the local database."));
            return false;
        }

        ui->edit_name->setText(host.name());
        ui->edit_address->setText(host.address());
        ui->edit_username->setText(host.username());
        ui->edit_password->setPassword(host.password());
        ui->edit_comment->setPlainText(host.comment());

        const int credential_index = ui->combo_credential->findData(QVariant::fromValue(host.credentialId()));
        ui->checkbox_saved_credentials->setChecked(credential_index >= 0);
        if (credential_index >= 0)
            ui->combo_credential->setCurrentIndex(credential_index);

        ui->combo_profile->setCurrentProfileId(host.profileId());

        group_id_ = host.groupId();
        modify_time_ = host.modifyTime();
    }

    ui->combo_group->selectGroup(group_id_);
    ui->checkbox_saved_credentials->setEnabled(ui->combo_credential->count() > 0);

    onSavedCredentialsToggled(ui->checkbox_saved_credentials->isChecked());

    if (host_found == Database::FindResult::UNREADABLE)
    {
        LOG(ERROR) << "Data of host" << entry_id_ << "could not be read";
        MsgBox::warning(this, tr("The data of the host is damaged. Enter it again."));
    }

    return true;
}
