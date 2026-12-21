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

#include "client/android/file_panel_widget.h"

#include <QDir>
#include <QHBoxLayout>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include "client/file_error_code.h"
#include "common/file_platform_util.h"
#include "common/gui_application.h"
#include "common/android/bottom_sheet.h"
#include "common/android/button.h"
#include "common/android/combo_box.h"
#include "common/android/dialog.h"
#include "common/android/icon_button.h"
#include "common/android/line_edit.h"
#include "common/android/message_dialog.h"
#include "common/android/tree_widget.h"
#include "proto/file_transfer.h"

namespace {

// Item data roles. A drive row carries kPathRole (its absolute path); a file/folder row carries the
// name and, for files, the size; kIsDirRole tells folders from files.
constexpr int kNameRole = Qt::UserRole;
constexpr int kIsDirRole = Qt::UserRole + 1;
constexpr int kSizeRole = Qt::UserRole + 2;
constexpr int kPathRole = Qt::UserRole + 3;

//--------------------------------------------------------------------------------------------------
QString parentPath(const QString& path)
{
    int from = path.endsWith('/') ? -2 : -1;
    int last_slash = path.lastIndexOf('/', from);
    if (last_slash == -1)
        return QString();

    return path.left(last_slash + 1);
}

//--------------------------------------------------------------------------------------------------
// The SVG resource for a storage location icon, by its type.
const char* driveIconPath(proto::file_transfer::DriveList::Item::Type type)
{
    switch (type)
    {
        case proto::file_transfer::DriveList::Item::TYPE_HOME_FOLDER:
            return ":/img/home.svg";

        case proto::file_transfer::DriveList::Item::TYPE_DESKTOP_FOLDER:
            return ":/img/desktop.svg";

        case proto::file_transfer::DriveList::Item::TYPE_DOWNLOAD_FOLDER:
            return ":/img/folder-downloads.svg";

        case proto::file_transfer::DriveList::Item::TYPE_PICTURES_FOLDER:
            return ":/img/folder-pictures.svg";

        case proto::file_transfer::DriveList::Item::TYPE_DOCUMENTS_FOLDER:
            return ":/img/folder-documents.svg";

        case proto::file_transfer::DriveList::Item::TYPE_CAMERA_FOLDER:
            return ":/img/folder-camera.svg";

        case proto::file_transfer::DriveList::Item::TYPE_SD_CARD:
            return ":/img/sd.svg";

        case proto::file_transfer::DriveList::Item::TYPE_FOLDER:
            return ":/img/folder.svg";

        default:
            return ":/img/hdd.svg";
    }
}

} // namespace

//--------------------------------------------------------------------------------------------------
FilePanelWidget::FilePanelWidget(FileTask::Target target, QWidget* parent)
    : QWidget(parent),
      target_(target),
      combo_path_(new ComboBox(this)),
      button_up_(new IconButton(":/img/material/arrow_upward.svg", this)),
      tree_list_(new TreeWidget(this))
{
    IconButton* refresh_button = new IconButton(":/img/material/refresh.svg", this);

    button_new_folder_ = new IconButton(":/img/material/create_new_folder.svg", this);
    button_delete_ = new IconButton(":/img/material/delete.svg", this);

    // All actions are grouped at the leading edge, in the same order as the desktop toolbar:
    // up, refresh, new folder, delete.
    QHBoxLayout* toolbar = new QHBoxLayout();
    toolbar->setContentsMargins(0, 0, 0, 0);
    toolbar->addWidget(button_up_);
    toolbar->addWidget(refresh_button);
    toolbar->addWidget(button_new_folder_);
    toolbar->addWidget(button_delete_);
    toolbar->addStretch();

    tree_list_->setColumnCount(1);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(combo_path_);
    layout->addLayout(toolbar);
    layout->addWidget(tree_list_, 1);

    connect(tree_list_, &QTreeWidget::itemClicked, this, &FilePanelWidget::onItemClicked);
    connect(tree_list_, &QTreeWidget::itemSelectionChanged, this, &FilePanelWidget::updateActions);
    connect(tree_list_, &TreeWidget::sig_itemLongPressed, this, &FilePanelWidget::showItemActions);
    connect(button_up_, &IconButton::clicked, this, &FilePanelWidget::onUpClicked);
    connect(button_new_folder_, &IconButton::clicked, this, &FilePanelWidget::onNewFolderClicked);
    connect(refresh_button, &IconButton::clicked, this, &FilePanelWidget::refresh);
    connect(button_delete_, &IconButton::clicked, this, &FilePanelWidget::onDeleteClicked);
    connect(combo_path_, &QComboBox::activated, this, &FilePanelWidget::onLocationActivated);

    button_up_->setEnabled(false);
    button_new_folder_->setEnabled(false);
    button_delete_->setEnabled(false);
}

//--------------------------------------------------------------------------------------------------
FilePanelWidget::~FilePanelWidget() = default;

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::setTitle(const QString& title)
{
    root_name_ = title;
    if (combo_path_->count() > 0)
        combo_path_->setItemText(0, root_name_);
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onDriveList(
    proto::file_transfer::ErrorCode error_code, const proto::file_transfer::DriveList& drive_list)
{
    if (error_code != proto::file_transfer::ERROR_CODE_SUCCESS)
    {
        showError(tr("Failed to get list of drives: %1").arg(fileErrorToString(error_code)));
        return;
    }

    tree_list_->clear();

    combo_path_->clear();
    combo_path_->addItem(GuiApplication::svgIcon(":/img/computer.svg"), root_name_, QString());

    for (int i = 0; i < drive_list.item_size(); ++i)
    {
        const proto::file_transfer::DriveList::Item& drive = drive_list.item(i);
        const QString path = QString::fromStdString(drive.path());

        // Named storages and special folders are labelled by their type; plain drives show the path.
        QString name;
        switch (drive.type())
        {
            case proto::file_transfer::DriveList::Item::TYPE_HOME_FOLDER:
                name = tr("Home Folder");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_DESKTOP_FOLDER:
                name = tr("Desktop");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_INTERNAL_STORAGE:
                name = tr("Internal Storage");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_SD_CARD:
                name = tr("SD Card");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_DOWNLOAD_FOLDER:
                name = tr("Downloads");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_CAMERA_FOLDER:
                name = tr("Camera");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_PICTURES_FOLDER:
                name = tr("Pictures");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_DOCUMENTS_FOLDER:
                name = tr("Documents");
                break;

            case proto::file_transfer::DriveList::Item::TYPE_FOLDER:
                name = QDir::cleanPath(path).section('/', -1);
                break;

            default:
                name = path;
                break;
        }

        const QIcon icon = GuiApplication::svgIcon(driveIconPath(drive.type()));

        QTreeWidgetItem* item = new QTreeWidgetItem(tree_list_, { name });
        item->setIcon(0, icon);
        item->setData(0, kPathRole, path);

        combo_path_->addItem(icon, name, path);
        combo_path_->setItemIndented(combo_path_->count() - 1);
    }

    // clear()/addItem reset the selection, so reselect the current location.
    selectCurrentLocation();
    updateActions();
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onFileList(
    proto::file_transfer::ErrorCode error_code, const proto::file_transfer::List& file_list)
{
    if (error_code != proto::file_transfer::ERROR_CODE_SUCCESS)
    {
        showError(tr("Failed to get list of files: %1").arg(fileErrorToString(error_code)));
        return;
    }

    tree_list_->clear();

    const QIcon folder_icon = GuiApplication::svgIcon(":/img/folder.svg");

    // Folders first, then files, both kept in the order the host reported.
    for (int i = 0; i < file_list.item_size(); ++i)
    {
        const proto::file_transfer::List::Item& entry = file_list.item(i);
        if (!entry.is_directory())
            continue;

        QTreeWidgetItem* item = new QTreeWidgetItem(tree_list_, { QString::fromStdString(entry.name()) });
        item->setIcon(0, folder_icon);
        item->setData(0, kNameRole, QString::fromStdString(entry.name()));
        item->setData(0, kIsDirRole, true);
    }

    for (int i = 0; i < file_list.item_size(); ++i)
    {
        const proto::file_transfer::List::Item& entry = file_list.item(i);
        if (entry.is_directory())
            continue;

        const QString name = QString::fromStdString(entry.name());
        QTreeWidgetItem* item = new QTreeWidgetItem(tree_list_, { name });
        item->setIcon(0, FilePlatformUtil::fileTypeInfo(name).first);
        item->setData(0, kNameRole, name);
        item->setData(0, kIsDirRole, false);
        item->setData(0, kSizeRole, static_cast<qint64>(entry.size()));
    }

    updateActions();
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onCreateDirectory(proto::file_transfer::ErrorCode error_code)
{
    if (error_code != proto::file_transfer::ERROR_CODE_SUCCESS)
    {
        showError(tr("Failed to create directory: %1").arg(fileErrorToString(error_code)));
        return;
    }

    refresh();
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::refresh()
{
    if (current_path_.isEmpty())
        emit sig_driveListRequested();
    else
        emit sig_fileListRequested(current_path_);
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::setTransferAllowed(bool allowed)
{
    // Only affects the per-item menu, read when it opens; nothing to repaint here.
    transfer_allowed_ = allowed;
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onItemClicked(QTreeWidgetItem* item, int /* column */)
{
    if (!item)
        return;

    const QVariant drive_path = item->data(0, kPathRole);
    if (drive_path.isValid())
    {
        setPath(drive_path.toString());
        return;
    }

    // A folder opens on tap; a file is just selected (by the view). Per-item actions (upload,
    // download, delete) are on long-press.
    if (item->data(0, kIsDirRole).toBool())
        setPath(itemPath(item->data(0, kNameRole).toString()) + "/");
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onLocationActivated(int index)
{
    setPath(combo_path_->itemData(index).toString());
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onUpClicked()
{
    if (current_path_.isEmpty())
        return;

    // Going up from a location root returns to the location list rather than the file-system parent,
    // which may be outside accessible storage.
    if (isLocationRoot(current_path_))
        setPath(QString());
    else
        setPath(parentPath(current_path_));
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onNewFolderClicked()
{
    if (current_path_.isEmpty())
        return;

    Dialog dialog(this);
    dialog.setTitle(tr("Create Folder"));

    LineEdit* name = new LineEdit(&dialog);
    name->setLabel(tr("Folder name"));
    dialog.contentLayout()->addWidget(name);

    Button* cancel = dialog.addButton(tr("Cancel"), Button::Role::TEXT);
    Button* accept = dialog.addButton(tr("Create"), Button::Role::FILLED);
    connect(cancel, &Button::clicked, &dialog, &QDialog::reject);
    connect(accept, &Button::clicked, &dialog, &QDialog::accept);

    if (dialog.exec() != QDialog::Accepted)
        return;

    const QString folder_name = name->text();
    if (folder_name.isEmpty())
        return;

    if (!FilePlatformUtil::isValidFileName(folder_name))
    {
        showError(tr("Name contains invalid characters."));
        return;
    }

    emit sig_createDirectoryRequested(itemPath(folder_name));
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::onDeleteClicked()
{
    const QList<QTreeWidgetItem*> selected = tree_list_->selectedItems();

    FileRemover::TaskList items;
    for (QTreeWidgetItem* item : selected)
    {
        // Drive rows cannot be removed; only files and folders are.
        if (item->data(0, kPathRole).isValid())
            continue;

        items.emplace_back(itemPath(item->data(0, kNameRole).toString()),
                           item->data(0, kIsDirRole).toBool());
    }

    if (items.empty())
        return;

    if (!MessageDialog::confirm(this, tr("Delete"), tr("Delete the selected items?"), tr("Delete")))
        return;

    emit sig_removeRequested(items);
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::setPath(const QString& path)
{
    // Keep a trailing separator so currentPath() can be concatenated with item names directly (a
    // location root like "/storage/emulated/0" arrives without one).
    current_path_ = path;
    if (!current_path_.isEmpty() && !current_path_.endsWith('/'))
        current_path_ += '/';

    selectCurrentLocation();

    // Show the full path in the address field; the drive list (empty path) falls back to the root
    // entry's name via the selected item. A folder deeper than a location root carries a folder icon
    // instead of the owning drive's icon.
    QString field = path;
    if (field.endsWith('/'))
        field.chop(1);

    QIcon field_icon;
    if (!path.isEmpty() && !isLocationRoot(path))
        field_icon = GuiApplication::svgIcon(":/img/folder.svg");

    combo_path_->setFieldText(field, field_icon);

    button_up_->setEnabled(!path.isEmpty());
    button_new_folder_->setEnabled(!path.isEmpty());

    emit sig_pathChanged(path);
    refresh();
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::selectCurrentLocation()
{
    // Item 0 is "This computer"; pick the location whose path is the longest prefix of the current
    // one, so a folder deep inside a drive still shows that drive as the selected location.
    int best_index = 0;
    int best_length = -1;

    for (int i = 1; i < combo_path_->count(); ++i)
    {
        const QString location = combo_path_->itemData(i).toString();
        if (current_path_.startsWith(location) && location.length() > best_length)
        {
            best_index = i;
            best_length = location.length();
        }
    }

    combo_path_->setCurrentIndex(best_index);
}

//--------------------------------------------------------------------------------------------------
bool FilePanelWidget::isLocationRoot(const QString& path) const
{
    QString trimmed = path;
    if (trimmed.endsWith('/'))
        trimmed.chop(1);

    for (int i = 1; i < combo_path_->count(); ++i)
    {
        QString location = combo_path_->itemData(i).toString();
        if (location.endsWith('/'))
            location.chop(1);

        if (location == trimmed)
            return true;
    }

    return false;
}

//--------------------------------------------------------------------------------------------------
QString FilePanelWidget::itemPath(const QString& name) const
{
    QString base = current_path_;
    if (!base.endsWith('/'))
        base += '/';

    return base + name;
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::updateActions()
{
    const QList<QTreeWidgetItem*> selected = tree_list_->selectedItems();

    bool has_selection = false;
    for (QTreeWidgetItem* item : selected)
    {
        // Drive rows cannot be removed.
        if (!item->data(0, kPathRole).isValid())
        {
            has_selection = true;
            break;
        }
    }

    button_delete_->setEnabled(has_selection);
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::showItemActions(QTreeWidgetItem* item)
{
    if (!item || item->data(0, kPathRole).isValid() || current_path_.isEmpty())
        return;

    const QString name = item->data(0, kNameRole).toString();
    const bool is_directory = item->data(0, kIsDirRole).toBool();
    const qint64 size = item->data(0, kSizeRole).toLongLong();

    BottomSheet* sheet = new BottomSheet(this);
    sheet->setTitle(name);

    // Upload/download is offered only when the other side has a destination folder open.
    const bool can_transfer = transfer_allowed_;
    if (can_transfer)
    {
        const bool is_local = (target_ == FileTask::Target::LOCAL);
        sheet->addItem(is_local ? tr("Upload") : tr("Download"),
                       is_local ? ":/img/material/upload.svg" : ":/img/material/download.svg");
    }
    sheet->addItem(tr("Delete"), ":/img/material/delete.svg");

    connect(sheet, &BottomSheet::sig_triggered, this,
            [this, name, is_directory, size, can_transfer](int index)
    {
        if (can_transfer && index == 0)
        {
            emit sig_sendRequested({ FileTransfer::Item(name, size, is_directory) });
        }
        else
        {
            if (!MessageDialog::confirm(this, tr("Delete"),
                    tr("Delete \"%1\"?").arg(name), tr("Delete")))
                return;

            FileRemover::TaskList items;
            items.emplace_back(itemPath(name), is_directory);
            emit sig_removeRequested(items);
        }
    });

    sheet->showSheet();
}

//--------------------------------------------------------------------------------------------------
void FilePanelWidget::showError(const QString& message)
{
    MessageDialog::info(this, tr("Error"), message);
}
