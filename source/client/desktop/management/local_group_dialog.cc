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

#include "client/desktop/management/local_group_dialog.h"

#include <QAbstractButton>
#include <QIcon>
#include <QPushButton>
#include <QTimer>

#include "base/logging.h"
#include "client/desktop/management/group_combo_box.h"
#include "client/desktop/management/ui_local_group_dialog.h"
#include "client/router/router_controller.h"
#include "client/storage/local_group_store.h"
#include "client/storage/user_settings.h"
#include "common/desktop/msg_box.h"

namespace {

constexpr int kMinNameLength = 1;

} // namespace

//--------------------------------------------------------------------------------------------------
LocalGroupDialog::LocalGroupDialog(qint64 group_id, qint64 parent_id, QWidget* parent)
    : QDialog(parent),
      ui(std::make_unique<Ui::LocalGroupDialog>()),
      group_id_(group_id),
      parent_id_(parent_id)
{
    LOG(INFO) << "Ctor";

    ui->setupUi(this);

    UserSettings settings;
    restoreGeometry(settings.dialogGeometry(objectName()));

    setWindowTitle(group_id_ != -1 ? tr("Edit Group") : tr("Add Group"));

    ui->edit_name->setMaxLength(LocalGroupConfig::kMaxNameLength);
    ui->edit_comment->setMaxLength(LocalGroupConfig::kMaxCommentLength);

    connect(&RouterController::instance(), &RouterController::sig_localGroupsChanged,
            this, &LocalGroupDialog::onLocalGroupsChanged);
    connect(ui->button_box, &QDialogButtonBox::clicked, this, &LocalGroupDialog::onButtonBoxClicked);
    ui->edit_name->setFocus();

    QTimer::singleShot(MilliSeconds::zero(), this, &LocalGroupDialog::onLoadData);
}

//--------------------------------------------------------------------------------------------------
LocalGroupDialog::~LocalGroupDialog()
{
    LOG(INFO) << "Dtor";

    UserSettings settings;
    settings.setDialogGeometry(objectName(), saveGeometry());
}

//--------------------------------------------------------------------------------------------------
void LocalGroupDialog::onLocalGroupsChanged()
{
    if (group_id_ == -1 || isHidden())
        return;

    LocalGroupConfig record;
    const Database::FindResult found = LocalGroupStore().find(group_id_, &record);

    if (found == Database::FindResult::FOUND && record.modifyTime() != modify_time_)
        onLoadData();
}

//--------------------------------------------------------------------------------------------------
void LocalGroupDialog::onButtonBoxClicked(QAbstractButton* button)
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

    if (name.length() > LocalGroupConfig::kMaxNameLength)
    {
        MsgBox::warning(this,
            tr("Too long name. The maximum length of the name is %n characters.",
               "", LocalGroupConfig::kMaxNameLength));
        ui->edit_name->setFocus();
        ui->edit_name->selectAll();
        return;
    }

    QString comment = ui->edit_comment->toPlainText();
    if (comment.length() > LocalGroupConfig::kMaxCommentLength)
    {
        MsgBox::warning(this,
            tr("Too long comment. The maximum length of the comment is %n characters.",
               "", LocalGroupConfig::kMaxCommentLength));
        ui->edit_comment->setFocus();
        ui->edit_comment->selectAll();
        return;
    }

    qint64 parent_id = ui->combo_parent_group->currentGroupId();

    LocalGroupStore store;

    QList<LocalGroupConfig> groups;
    if (!store.list(parent_id, &groups))
    {
        LOG(ERROR) << "Unable to read the groups of the selected parent group";
        MsgBox::warning(this, tr("Failed to read the list of groups."));
        return;
    }

    for (const LocalGroupConfig& existing : std::as_const(groups))
    {
        if (existing.id() != group_id_ && existing.name() == name)
        {
            MsgBox::warning(this,
                tr("A group with this name already exists in the selected parent group."));
            ui->edit_name->setFocus();
            return;
        }
    }

    LocalGroupConfig group;
    group.setId(group_id_);
    group.setParentId(parent_id);
    group.setName(name);
    group.setComment(ui->edit_comment->toPlainText());

    if (group_id_ == -1)
    {
        if (!store.add(group))
        {
            MsgBox::warning(this, tr("Unable to add group"));
            LOG(INFO) << "Unable to add group to database";
            return;
        }
    }
    else
    {
        if (!store.modify(group))
        {
            MsgBox::warning(this, tr("Unable to modify group"));
            LOG(INFO) << "Unable to modify group in database";
            return;
        }
    }

    RouterController::startSyncRecordExchange();
    accept();
}

//--------------------------------------------------------------------------------------------------
void LocalGroupDialog::onLoadData()
{
    LocalGroupStore store;

    if (group_id_ != -1)
    {
        LocalGroupConfig group;
        if (store.find(group_id_, &group) != Database::FindResult::FOUND)
        {
            LOG(ERROR) << "Unable to find group with id" << group_id_;
            MsgBox::warning(this, tr("Failed to read the group."));
            reject();
            return;
        }

        ui->edit_name->setText(group.name());
        ui->edit_comment->setPlainText(group.comment());
        parent_id_ = group.parentId();
        modify_time_ = group.modifyTime();
    }

    QList<LocalGroupConfig> all_groups;
    if (!store.all(&all_groups))
    {
        // With the list empty, saving would silently move the group to the root.
        LOG(ERROR) << "Unable to read the list of groups";
        MsgBox::warning(this, tr("Failed to read the list of groups."));
        reject();
        return;
    }

    QList<GroupComboBox::Entry> entries;
    entries.reserve(all_groups.size());

    for (const LocalGroupConfig& group : std::as_const(all_groups))
    {
        GroupComboBox::Entry& entry = entries.emplaceBack();
        entry.id = group.id();
        entry.parent_id = group.parentId();
        entry.name = group.name();
    }

    ui->combo_parent_group->loadGroups(tr("Personal"), QIcon(":/img/folder.svg"), entries, group_id_);
    ui->combo_parent_group->selectGroup(parent_id_);
}
