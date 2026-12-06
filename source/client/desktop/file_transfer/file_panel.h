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

#ifndef CLIENT_DESKTOP_FILE_TRANSFER_FILE_PANEL_H
#define CLIENT_DESKTOP_FILE_TRANSFER_FILE_PANEL_H

#include <QWidget>

#include <memory>

#include "client/file_remover.h"
#include "client/file_transfer.h"

namespace Ui {
class FilePanel;
} // namespace Ui

class IconTextButton;

namespace proto::file_transfer {
enum ErrorCode : int;
class DriveList;
class List;
} // namespace proto::file_transfer

class FilePanel final : public QWidget
{
    Q_OBJECT

public:
    explicit FilePanel(QWidget* parent = nullptr);
    ~FilePanel() final;

    void onDriveList(proto::file_transfer::ErrorCode error_code, const proto::file_transfer::DriveList& drive_list);
    void onFileList(proto::file_transfer::ErrorCode error_code, const proto::file_transfer::List& file_list);
    void onCreateDirectory(proto::file_transfer::ErrorCode error_code);
    void onRename(proto::file_transfer::ErrorCode error_code);

    void setPanelName(const QString& name);
    void setMimeType(const QString& mime_type);
    void setTransferAllowed(bool allowed);
    void setTransferEnabled(bool enabled);
    void setMirrored(bool mirrored);

    QString currentPath() const;
    void setStartPath(const QString& path);
    void openPath(const QString& path);
    bool isCurrentPathListed() const;
    QList<FileTransfer::Item> items() const;
    QStringList selectItems(const QStringList& names);
    bool sendSelection();
    void removeSelected();
    void removeSelectedConfirmed();
    void createFolder(const QString& name);
    void renameItem(const QString& old_name, const QString& new_name);

    QVariantMap saveState() const;
    void restoreState(const QVariantMap& state);

signals:
    void sig_driveList();
    void sig_fileList(const QString& path);
    void sig_rename(const QString& old_name, const QString& new_name);
    void sig_createDirectory(const QString& path);
    void sig_removeItems(FilePanel* sender, const FileRemover::TaskList& items);
    void sig_sendItems(FilePanel* sender, const QList<FileTransfer::Item>& items);
    void sig_receiveItems(FilePanel* sender,
                          const QString& folder,
                          const QList<FileTransfer::Item>& items);
    void sig_pathChanged(FilePanel* sender, const QString& path);

public slots:
    void refresh();

protected:
    // QWidget implementation.
    void keyPressEvent(QKeyEvent* event) final;
    void changeEvent(QEvent* event) final;

private slots:
    void onPathChanged(const QString& path);
    void onListItemActivated(const QModelIndex& index);
    void onListSelectionChanged();
    void onListContextMenu(const QPoint& point);
    void onNameChangeRequest(const QString& old_name, const QString& new_name);
    void onCreateFolderRequest(const QString& name);

    void toChildFolder(const QString& child_name);
    void toParentFolder();
    void addFolder();
    void sendSelected();

private:
    FileRemover::TaskList selectedRemoveTasks() const;
    void showError(const QString& message);
    void applyMirrored();

    std::unique_ptr<Ui::FilePanel> ui;
    IconTextButton* send_button_ = nullptr;

    bool transfer_allowed_ = false;
    bool transfer_enabled_ = false;
    bool mirrored_ = false;
    bool refreshing_ = false;
    bool start_path_pending_ = false;

    Q_DISABLE_COPY_MOVE(FilePanel)
};

#endif // CLIENT_DESKTOP_FILE_TRANSFER_FILE_PANEL_H
