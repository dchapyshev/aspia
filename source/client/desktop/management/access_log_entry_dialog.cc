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

#include "client/desktop/management/access_log_entry_dialog.h"

#include <QClipboard>
#include <QMenu>

#include "base/auto_qpointer.h"
#include "base/logging.h"
#include "client/desktop/management/access_log_list_model.h"
#include "client/desktop/management/ui_access_log_entry_dialog.h"
#include "client/storage/user_settings.h"

//--------------------------------------------------------------------------------------------------
AccessLogEntryDialog::AccessLogEntryDialog(const AccessLogListModel& model, int row, QWidget* parent)
    : QDialog(parent),
      ui(std::make_unique<Ui::AccessLogEntryDialog>())
{
    LOG(TRACE) << "Ctor";
    ui->setupUi(this);

    for (int column = 0; column < model.columnCount(); ++column)
    {
        // The text in the table does not include the seconds.
        const bool is_time = column == static_cast<int>(AccessLogListModel::Column::TIME);
        const int role = is_time ? Qt::ToolTipRole : Qt::DisplayRole;

        QTreeWidgetItem* item = new QTreeWidgetItem(ui->tree_entry);
        item->setText(0, model.headerData(column, Qt::Horizontal, Qt::DisplayRole).toString());
        item->setText(1, model.index(row, column).data(role).toString());
    }

    ui->tree_entry->resizeColumnToContents(0);

    ui->tree_entry->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->tree_entry, &QWidget::customContextMenuRequested,
            this, &AccessLogEntryDialog::onContextMenu);

    UserSettings settings;
    restoreGeometry(settings.dialogGeometry(objectName()));

    connect(ui->button_box, &QDialogButtonBox::rejected, this, &AccessLogEntryDialog::reject);
}

//--------------------------------------------------------------------------------------------------
AccessLogEntryDialog::~AccessLogEntryDialog()
{
    LOG(TRACE) << "Dtor";

    UserSettings settings;
    settings.setDialogGeometry(objectName(), saveGeometry());
}

//--------------------------------------------------------------------------------------------------
void AccessLogEntryDialog::onContextMenu(const QPoint& pos)
{
    const QTreeWidgetItem* item = ui->tree_entry->itemAt(pos);
    if (!item)
        return;

    const QString value = item->text(1);
    const QString row = item->text(0) + ": " + value;

    AutoQPointer<QMenu> menu(new QMenu(this));

    const QIcon copy_icon(":/img/copy.svg");
    QAction* copy_row = menu->addAction(copy_icon, tr("Copy Row"));
    QAction* copy_value = menu->addAction(copy_icon, tr("Copy Value"));
    copy_value->setEnabled(!value.isEmpty());

    QAction* action = menu->exec(ui->tree_entry->viewport()->mapToGlobal(pos));
    if (!action)
        return;

    if (action == copy_row)
        QApplication::clipboard()->setText(row);
    else if (action == copy_value)
        QApplication::clipboard()->setText(value);
}
