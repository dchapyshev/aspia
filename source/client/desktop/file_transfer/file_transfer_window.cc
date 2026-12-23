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

#include "client/desktop/file_transfer/file_transfer_window.h"

#include "base/logging.h"
#include "base/net/udp_channel.h"
#include "client/file_error_code.h"
#include "client/desktop/file_transfer/address_bar_model.h"
#include "client/desktop/file_transfer/file_mime_data.h"
#include "client/desktop/file_transfer/file_remove_widget.h"
#include "client/desktop/file_transfer/file_transfer_widget.h"
#include "client/desktop/file_transfer/ui_file_transfer_window.h"
#include "client/storage/instance_settings.h"
#include "client/workers/file_worker.h"
#include "common/desktop/msg_box.h"
#include "proto/peer.h"

namespace {

const char kGeometryKey[] = "geometry";
const char kSplitterKey[] = "splitter";
const char kLocalPanelKey[] = "local_panel";
const char kRemotePanelKey[] = "remote_panel";

} // namespace

//--------------------------------------------------------------------------------------------------
FileTransferWindow::FileTransferWindow(QWidget* parent)
    : ClientWindow(proto::peer::SESSION_TYPE_FILE_TRANSFER, parent),
      ui(std::make_unique<Ui::FileTransferWindow>())
{
    LOG(INFO) << "Ctor";

    ui->setupUi(this);

    QString mime_type = FileMimeData::createMimeType();

    initPanel(FileTask::Target::LOCAL, tr("Local Computer"), mime_type, ui->local_panel);
    initPanel(FileTask::Target::REMOTE, tr("Remote Computer"), mime_type, ui->remote_panel);

    connect(ui->transfer_widget, &FileTransferWidget::sig_finished,
            this, &FileTransferWindow::onTransferWidgetFinished);
    connect(ui->remove_widget, &FileRemoveWidget::sig_finished,
            this, &FileTransferWindow::onRemoveWidgetFinished);

    ui->local_panel->setFocus();
}

//--------------------------------------------------------------------------------------------------
FileTransferWindow::~FileTransferWindow()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
QVariantMap FileTransferWindow::saveState() const
{
    QVariantMap state;
    state.insert(kGeometryKey, isWindow() ? saveGeometry() : window_geometry_);
    state.insert(kSplitterKey, ui->splitter->saveState());
    state.insert(kLocalPanelKey, ui->local_panel->saveState());
    state.insert(kRemotePanelKey, ui->remote_panel->saveState());
    return state;
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::restoreState(const QVariantMap& state)
{
    window_geometry_ = state.value(kGeometryKey).toByteArray();
    restoreGeometry(window_geometry_);
    ui->splitter->restoreState(state.value(kSplitterKey).toByteArray());
    ui->local_panel->restoreState(state.value(kLocalPanelKey).toMap());
    ui->remote_panel->restoreState(state.value(kRemotePanelKey).toMap());
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::refresh()
{
    ui->local_panel->refresh();
    ui->remote_panel->refresh();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onInternalReset()
{
    if (!ui->transfer_widget->isHidden())
        ui->transfer_widget->stop();

    if (!ui->remove_widget->isHidden())
        ui->remove_widget->stop();

    ui->remote_panel->setPanelName(tr("Remote Computer"));
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onRegisterWorkers()
{
    LOG(INFO) << "Register workers";

    std::unique_ptr<FileWorker> file_worker = std::make_unique<FileWorker>();
    file_worker_ = file_worker.get();
    addWorker(std::move(file_worker));

    // Replies from the session update the panels; errors close the window.
    connect(file_worker_, &FileWorker::sig_errorOccurred,
            this, &FileTransferWindow::onErrorOccurred, Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_driveListReply,
            this, &FileTransferWindow::onDriveList, Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_fileListReply,
            this, &FileTransferWindow::onFileList, Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_createDirectoryReply,
            this, &FileTransferWindow::onCreateDirectory, Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_renameReply,
            this, &FileTransferWindow::onRename, Qt::QueuedConnection);

    // The panels drive the session through these requests.
    connect(this, &FileTransferWindow::sig_driveListRequest,
            file_worker_, &FileWorker::onDriveListRequest, Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_fileListRequest,
            file_worker_, &FileWorker::onFileListRequest, Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_createDirectoryRequest,
            file_worker_, &FileWorker::onCreateDirectoryRequest, Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_renameRequest,
            file_worker_, &FileWorker::onRenameRequest, Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_removeRequest,
            file_worker_, &FileWorker::onRemoveRequest, Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_transferRequest,
            file_worker_, &FileWorker::onTransferRequest, Qt::QueuedConnection);

    connect(networkWorker(), &NetworkWorker::sig_metrics,
            this, &FileTransferWindow::onNetworkMetrics, Qt::QueuedConnection);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onSessionStarted()
{
    LOG(INFO) << "File transfer session started";

    if (!session_started_)
    {
        session_started_ = true;

        InstanceSettings settings;
        ui->local_panel->setStartPath(settings.fileTransferLocalPath());
        ui->remote_panel->setStartPath(settings.fileTransferRemotePath(sessionState()->host()));
    }

    show();
    activateWindow();
    refresh();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::closeEvent(QCloseEvent* event)
{
    LOG(INFO) << "Close event detected";

    if (ui->transfer_widget->isVisible())
    {
        LOG(INFO) << "Stopping transfer widget";
        ui->transfer_widget->requestStop();
    }

    if (ui->remove_widget->isVisible())
    {
        LOG(INFO) << "Stopping remove widget";
        ui->remove_widget->requestStop();
    }

    if (session_started_)
    {
        InstanceSettings settings;
        settings.setFileTransferLocalPath(openedFolder(FileTask::Target::LOCAL));
        settings.setFileTransferRemotePath(sessionState()->host(), openedFolder(FileTask::Target::REMOTE));
    }

    ClientWindow::closeEvent(event);
}

//--------------------------------------------------------------------------------------------------
QString FileTransferWindow::mcpCurrentPath(FileTask::Target target) const
{
    return openedFolder(target);
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpOpenPath(FileTask::Target target, const QString& path)
{
    if (mcpIsBusy())
        return false;

    FilePanel* panel = filePanel(target);

    // A wrong path brings up a warning that must not hold the reply of the tool.
    QMetaObject::invokeMethod(panel, [panel, path]()
    {
        panel->openPath(path.isEmpty() ? AddressBarModel::computerPath() : path);
    }, Qt::QueuedConnection);

    return true;
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpIsCurrentPathListed(FileTask::Target target) const
{
    return filePanel(target)->isCurrentPathListed();
}

//--------------------------------------------------------------------------------------------------
QList<FileTransfer::Item> FileTransferWindow::mcpCurrentItems(FileTask::Target target) const
{
    return filePanel(target)->items();
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpIsBusy() const
{
    return !ui->transfer_widget->isHidden() || !ui->remove_widget->isHidden();
}

//--------------------------------------------------------------------------------------------------
QStringList FileTransferWindow::mcpSelectItems(FileTask::Target target, const QStringList& names)
{
    return filePanel(target)->selectItems(names);
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpSendSelection(FileTask::Target target, bool replace_existing)
{
    // The panel starts the transfer right in this call.
    replace_existing_ = replace_existing;
    const bool sent = filePanel(target)->sendSelection();
    replace_existing_ = false;
    return sent;
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpRemoveSelection(FileTask::Target target, bool confirmed)
{
    if (mcpIsBusy())
        return false;

    FilePanel* panel = filePanel(target);
    if (confirmed)
    {
        panel->removeSelectedConfirmed();
        return true;
    }

    // The question to the user must not hold the reply of the tool.
    QMetaObject::invokeMethod(panel, [panel]() { panel->removeSelected(); }, Qt::QueuedConnection);
    return true;
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpCreateFolder(FileTask::Target target, const QString& name)
{
    if (mcpIsBusy())
        return false;

    // A wrong name brings up a warning that must not hold the reply of the tool.
    FilePanel* panel = filePanel(target);
    QMetaObject::invokeMethod(panel, [panel, name]() { panel->createFolder(name); }, Qt::QueuedConnection);
    return true;
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpRenameItem(FileTask::Target target, const QString& old_name, const QString& new_name)
{
    if (mcpIsBusy())
        return false;

    // A wrong name brings up a warning that must not hold the reply of the tool.
    FilePanel* panel = filePanel(target);
    QMetaObject::invokeMethod(panel, [panel, old_name, new_name]()
    {
        panel->renameItem(old_name, new_name);
    }, Qt::QueuedConnection);
    return true;
}

//--------------------------------------------------------------------------------------------------
McpController::FileTransferWindow::TaskState FileTransferWindow::mcpTaskState() const
{
    TaskState state;

    if (!ui->transfer_widget->isHidden())
    {
        state.task = TaskState::Task::TRANSFER;
        state.total_progress = ui->transfer_widget->totalProgress();
        state.current_progress = ui->transfer_widget->currentProgress();
    }
    else if (!ui->remove_widget->isHidden())
    {
        state.task = TaskState::Task::REMOVAL;
        state.total_progress = ui->remove_widget->progress();
    }

    state.dialog = ui->transfer_widget->errorText();
    if (state.dialog.isEmpty())
        state.dialog = ui->remove_widget->errorText();

    if (state.dialog.isEmpty())
    {
        if (MsgBox* message_box = shownMessageBox())
            state.dialog = message_box->text();
    }

    return state;
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpCloseDialog(bool abort)
{
    if (ui->transfer_widget->closeError(abort) || ui->remove_widget->closeError(abort))
        return true;

    MsgBox* message_box = shownMessageBox();
    if (!message_box)
        return false;

    message_box->reject();
    return true;
}

//--------------------------------------------------------------------------------------------------
bool FileTransferWindow::mcpCancelTask()
{
    if (!ui->transfer_widget->isHidden())
    {
        ui->transfer_widget->requestStop();
        return true;
    }

    if (!ui->remove_widget->isHidden())
    {
        ui->remove_widget->requestStop();
        return true;
    }

    return false;
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onErrorOccurred(proto::file_transfer::ErrorCode error_code)
{
    LOG(ERROR) << "Session error:" << error_code;
    MsgBox::warning(this,
                                tr("Session error: %1").arg(fileErrorToString(error_code)));
    close();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onDriveList(
    FileTask::Target target, proto::file_transfer::ErrorCode error_code,
    const proto::file_transfer::DriveList& drive_list)
{
    if (target == FileTask::Target::LOCAL)
    {
        ui->local_panel->onDriveList(error_code, drive_list);
    }
    else
    {
        DCHECK_EQ(target, FileTask::Target::REMOTE);
        ui->remote_panel->onDriveList(error_code, drive_list);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onFileList(
    FileTask::Target target, proto::file_transfer::ErrorCode error_code,
    const proto::file_transfer::List& file_list)
{
    if (target == FileTask::Target::LOCAL)
    {
        ui->local_panel->onFileList(error_code, file_list);
    }
    else
    {
        DCHECK_EQ(target, FileTask::Target::REMOTE);
        ui->remote_panel->onFileList(error_code, file_list);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onCreateDirectory(
    FileTask::Target target, proto::file_transfer::ErrorCode error_code)
{
    if (target == FileTask::Target::LOCAL)
    {
        ui->local_panel->onCreateDirectory(error_code);
    }
    else
    {
        DCHECK_EQ(target, FileTask::Target::REMOTE);
        ui->remote_panel->onCreateDirectory(error_code);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onRename(
    FileTask::Target target, proto::file_transfer::ErrorCode error_code)
{
    if (target == FileTask::Target::LOCAL)
    {
        ui->local_panel->onRename(error_code);
    }
    else
    {
        DCHECK_EQ(target, FileTask::Target::REMOTE);
        ui->remote_panel->onRename(error_code);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::removeItems(FilePanel* sender, const FileRemover::TaskList& items)
{
    FileTask::Target target;

    if (sender == ui->local_panel)
    {
        target = FileTask::Target::LOCAL;
    }
    else
    {
        DCHECK_EQ(sender, ui->remote_panel);
        target = FileTask::Target::REMOTE;
    }

    ui->remove_widget->reset();
    ui->remove_widget->setVisible(true);

    setFilePanelsEnabled(false);

    FileRemover* remover = new FileRemover(target, items);
    remover->moveToThread(file_worker_->thread());

    connect(remover, &FileRemover::sig_started, ui->remove_widget, &FileRemoveWidget::start,
            Qt::QueuedConnection);
    connect(remover, &FileRemover::sig_finished, ui->remove_widget, &FileRemoveWidget::stop,
            Qt::QueuedConnection);
    connect(remover, &FileRemover::sig_errorOccurred, ui->remove_widget, &FileRemoveWidget::errorOccurred,
            Qt::QueuedConnection);
    connect(remover, &FileRemover::sig_progressChanged, ui->remove_widget, &FileRemoveWidget::setCurrentProgress,
            Qt::QueuedConnection);
    connect(ui->remove_widget, &FileRemoveWidget::sig_action, remover, &FileRemover::setAction,
            Qt::QueuedConnection);
    connect(ui->remove_widget, &FileRemoveWidget::sig_stop, remover, &FileRemover::stop,
            Qt::QueuedConnection);

    emit sig_removeRequest(remover);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::sendItems(
    FilePanel* sender, const QList<FileTransfer::Item>& items)
{
    if (sender == ui->local_panel)
    {
        transferItems(FileTransfer::Type::UPLOADER,
                      ui->local_panel->currentPath(),
                      ui->remote_panel->currentPath(),
                      items);
    }
    else
    {
        DCHECK(sender == ui->remote_panel);

        transferItems(FileTransfer::Type::DOWNLOADER,
                      ui->remote_panel->currentPath(),
                      ui->local_panel->currentPath(),
                      items);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::receiveItems(
    FilePanel* sender, const QString& target_folder, const QList<FileTransfer::Item>& items)
{
    if (sender == ui->local_panel)
    {
        transferItems(FileTransfer::Type::DOWNLOADER,
                      ui->remote_panel->currentPath(),
                      target_folder,
                      items);
    }
    else
    {
        DCHECK(sender == ui->remote_panel);

        transferItems(FileTransfer::Type::UPLOADER,
                      ui->local_panel->currentPath(),
                      target_folder,
                      items);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onPathChanged(FilePanel* sender, const QString& path)
{
    bool allow = path != AddressBarModel::computerPath();

    if (sender == ui->local_panel)
    {
        ui->remote_panel->setTransferAllowed(allow);
    }
    else
    {
        DCHECK(sender == ui->remote_panel);
        ui->local_panel->setTransferAllowed(allow);

    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onTransferWidgetFinished()
{
    ui->transfer_widget->setVisible(false);
    setFilePanelsEnabled(true);
    refresh();
    activateWindow();
    setFocus();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onRemoveWidgetFinished()
{
    ui->remove_widget->setVisible(false);
    setFilePanelsEnabled(true);
    refresh();
    activateWindow();
    setFocus();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onNetworkMetrics(const NetworkWorker::Metrics& metrics)
{
    QString connection_type = "TCP";
    if (metrics.udp_method != UdpMethod::DISABLED)
        connection_type = "UDP " + UdpChannel::methodToString(metrics.udp_method);

    ui->remote_panel->setPanelName(QString("%1 (%2)").arg(tr("Remote Computer"), connection_type));
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::transferItems(
    FileTransfer::Type type, const QString& source_path, const QString& target_path,
    const QList<FileTransfer::Item>& items)
{
    ui->transfer_widget->reset();
    ui->transfer_widget->setVisible(true);

    setFilePanelsEnabled(false);

    FileTransfer* transfer = new FileTransfer(type, source_path, target_path, items);
    if (replace_existing_)
    {
        transfer->setActionForErrorType(
            FileTransfer::Error::Type::ALREADY_EXISTS, FileTransfer::Error::ACTION_REPLACE_ALL);
    }

    transfer->moveToThread(file_worker_->thread());

    connect(transfer, &FileTransfer::sig_started, ui->transfer_widget, &FileTransferWidget::start,
            Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_finished, ui->transfer_widget, &FileTransferWidget::stop,
            Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_errorOccurred, ui->transfer_widget, &FileTransferWidget::errorOccurred,
            Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_currentItemChanged, ui->transfer_widget, &FileTransferWidget::setCurrentItem,
            Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_metrics, ui->transfer_widget, &FileTransferWidget::onMetrics,
            Qt::QueuedConnection);

    connect(ui->transfer_widget, &FileTransferWidget::sig_action, transfer, &FileTransfer::setAction,
            Qt::QueuedConnection);
    connect(ui->transfer_widget, &FileTransferWidget::sig_stop, transfer, &FileTransfer::stop,
            Qt::QueuedConnection);

    emit sig_transferRequest(transfer);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::initPanel(
    FileTask::Target target, const QString& title, const QString& mime_type, FilePanel* panel)
{
    LOG(INFO) << "Init file manager panel (target=" << static_cast<int>(target) << ")";

    panel->setPanelName(title);
    panel->setMimeType(mime_type);
    panel->setMirrored(target == FileTask::Target::REMOTE);

    connect(panel, &FilePanel::sig_driveList, this, [this, target]()
    {
        emit sig_driveListRequest(target);
    });

    connect(panel, &FilePanel::sig_fileList, this, [this, target](const QString& path)
    {
        emit sig_fileListRequest(target, path);
    });

    connect(panel, &FilePanel::sig_rename,
            this, [this, target](const QString& old_path, const QString& new_path)
    {
        emit sig_renameRequest(target, old_path, new_path);
    });

    connect(panel, &FilePanel::sig_createDirectory, this, [this, target](const QString& path)
    {
        emit sig_createDirectoryRequest(target, path);
    });

    connect(panel, &FilePanel::sig_removeItems, this, &FileTransferWindow::removeItems);
    connect(panel, &FilePanel::sig_sendItems, this, &FileTransferWindow::sendItems);
    connect(panel, &FilePanel::sig_receiveItems, this, &FileTransferWindow::receiveItems);
    connect(panel, &FilePanel::sig_pathChanged, this, &FileTransferWindow::onPathChanged);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::setFilePanelsEnabled(bool enabled)
{
    ui->local_panel->setEnabled(enabled);
    ui->remote_panel->setEnabled(enabled);
}

//--------------------------------------------------------------------------------------------------
FilePanel* FileTransferWindow::filePanel(FileTask::Target target) const
{
    return target == FileTask::Target::LOCAL ? ui->local_panel : ui->remote_panel;
}

//--------------------------------------------------------------------------------------------------
QString FileTransferWindow::openedFolder(FileTask::Target target) const
{
    const QString path = filePanel(target)->currentPath();
    return path == AddressBarModel::computerPath() ? QString() : path;
}

//--------------------------------------------------------------------------------------------------
MsgBox* FileTransferWindow::shownMessageBox() const
{
    const QList<MsgBox*> message_boxes = findChildren<MsgBox*>();
    for (MsgBox* message_box : message_boxes)
    {
        if (message_box->isVisible())
            return message_box;
    }

    return nullptr;
}
