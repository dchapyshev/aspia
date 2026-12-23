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

#ifndef CLIENT_DESKTOP_FILE_TRANSFER_FILE_TRANSFER_WINDOW_H
#define CLIENT_DESKTOP_FILE_TRANSFER_FILE_TRANSFER_WINDOW_H

#include <QPointer>

#include <memory>

#include "client/file_remover.h"
#include "client/file_transfer.h"
#include "client/desktop/client_window.h"
#include "client/mcp/mcp_controller.h"

namespace Ui {
class FileTransferWindow;
} // namespace Ui

class FilePanel;
class MsgBox;
class FileWorker;

class FileTransferWindow final
    : public ClientWindow,
      public McpController::FileTransferWindow
{
    Q_OBJECT

public:
    explicit FileTransferWindow(QWidget* parent = nullptr);
    ~FileTransferWindow() final;

    // ClientWindow implementation.
    QVariantMap saveState() const final;
    void restoreState(const QVariantMap& state) final;

    void refresh();

signals:
    void sig_driveListRequest(FileTask::Target target);
    void sig_fileListRequest(FileTask::Target target, const QString& path);
    void sig_createDirectoryRequest(FileTask::Target target, const QString& path);
    void sig_renameRequest(FileTask::Target target, const QString& old_path, const QString& new_path);
    void sig_removeRequest(FileRemover* remover);
    void sig_transferRequest(FileTransfer* transfer);

protected:
    // ClientWindow implementation.
    void onInternalReset() final;
    void onRegisterWorkers() final;
    void onSessionStarted() final;

    // QWidget implementation.
    void closeEvent(QCloseEvent* event) final;

    // McpController::FileTransferWindow implementation.
    QString mcpCurrentPath(FileTask::Target target) const final;
    bool mcpOpenPath(FileTask::Target target, const QString& path) final;
    bool mcpIsCurrentPathListed(FileTask::Target target) const final;
    QList<FileTransfer::Item> mcpCurrentItems(FileTask::Target target) const final;
    bool mcpIsBusy() const final;
    QStringList mcpSelectItems(FileTask::Target target, const QStringList& names) final;
    bool mcpSendSelection(FileTask::Target target, bool replace_existing) final;
    bool mcpRemoveSelection(FileTask::Target target, bool confirmed) final;
    bool mcpCreateFolder(FileTask::Target target, const QString& name) final;
    bool mcpRenameItem(FileTask::Target target, const QString& old_name, const QString& new_name) final;
    TaskState mcpTaskState() const final;
    bool mcpCloseDialog(bool abort) final;
    bool mcpCancelTask() final;

private slots:
    void onErrorOccurred(proto::file_transfer::ErrorCode error_code);
    void onDriveList(FileTask::Target target,
                     proto::file_transfer::ErrorCode error_code,
                     const proto::file_transfer::DriveList& drive_list);
    void onFileList(FileTask::Target target,
                    proto::file_transfer::ErrorCode error_code,
                    const proto::file_transfer::List& file_list);
    void onCreateDirectory(FileTask::Target target, proto::file_transfer::ErrorCode error_code);
    void onRename(FileTask::Target target, proto::file_transfer::ErrorCode error_code);
    void removeItems(FilePanel* sender, const FileRemover::TaskList& items);
    void sendItems(FilePanel* sender, const QList<FileTransfer::Item>& items);
    void receiveItems(FilePanel* sender,
                      const QString& target_folder,
                      const QList<FileTransfer::Item>& items);
    void onPathChanged(FilePanel* sender, const QString& path);
    void onTransferWidgetFinished();
    void onRemoveWidgetFinished();
    void onNetworkMetrics(const NetworkWorker::Metrics& metrics);

private:
    void transferItems(FileTransfer::Type type,
                       const QString& source_path,
                       const QString& target_path,
                       const QList<FileTransfer::Item>& items);

    void initPanel(FileTask::Target target,
                   const QString& title,
                   const QString& mime_type,
                   FilePanel* panel);

    void setFilePanelsEnabled(bool enabled);
    FilePanel* filePanel(FileTask::Target target) const;
    QString openedFolder(FileTask::Target target) const;
    MsgBox* shownMessageBox() const;

    std::unique_ptr<Ui::FileTransferWindow> ui;
    QByteArray window_geometry_;
    QPointer<FileWorker> file_worker_;
    bool replace_existing_ = false;
    bool session_started_ = false;

    Q_DISABLE_COPY_MOVE(FileTransferWindow)
};

#endif // CLIENT_DESKTOP_FILE_TRANSFER_FILE_TRANSFER_WINDOW_H
