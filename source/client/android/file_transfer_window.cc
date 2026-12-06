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

#include "client/android/file_transfer_window.h"

#include <QHBoxLayout>
#include <QResizeEvent>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "base/logging.h"
#include "base/net/tcp_channel.h"
#include "base/peer/host_id.h"
#include "base/threading/worker.h"
#include "client/session_keeper.h"
#include "client/session_state.h"
#include "client/android/file_panel_widget.h"
#include "client/android/file_progress_sheet.h"
#include "client/android/host_key_dialog.h"
#include "client/android/session_status_widget.h"
#include "client/router/router_controller.h"
#include "client/storage/local_host_store.h"
#include "client/storage/profile_store.h"
#include "client/storage/router_host_store.h"
#include "client/storage/settings_store.h"
#include "client/workers/file_worker.h"
#include "client/workers/network_worker.h"
#include "common/android/app_bar.h"
#include "common/android/message_dialog.h"
#include "common/android/tab_bar.h"
#include "proto/peer.h"
#include "proto/router_client.h"
#include "proto/router_constants.h"

//--------------------------------------------------------------------------------------------------
FileTransferWindow::FileTransferWindow(const HostConfig& host, bool credentials_saved, QWidget* parent)
    : QWidget(parent),
      host_(host),
      credentials_saved_(credentials_saved),
      app_bar_(new AppBar(this)),
      stack_(new QStackedWidget(this)),
      status_widget_(new SessionStatusWidget(this)),
      local_panel_(new FilePanelWidget(FileTask::Target::LOCAL, this)),
      remote_panel_(new FilePanelWidget(FileTask::Target::REMOTE, this))
{
    const QString host_title = host_.name().isEmpty() ? host_.address() : host_.name();

    app_bar_->setTitle(tr("File Transfer"));
    app_bar_->setBackVisible(true);
    app_bar_->setBottomBorderVisible(false);
    connect(app_bar_, &AppBar::sig_backClicked, this, &FileTransferWindow::sig_closed);

    local_panel_->setTitle(tr("This Device"));
    remote_panel_->setTitle(host_title);

    // Ignored horizontal policy drops the panels' minimum width from the layout calculation. Without
    // it the two panels' minimums add up and stretch the top-level window wider than the screen (the
    // right panel/tab then renders off-screen). The panel contents scale down fine.
    local_panel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    remote_panel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    connect(status_widget_, &SessionStatusWidget::sig_reconnectRequested,
            this, &FileTransferWindow::onReconnect);
    connect(status_widget_, &SessionStatusWidget::sig_cancelRequested,
            this, &FileTransferWindow::sig_closed);

    // Switcher shown only on a narrow screen.
    tab_bar_ = new TabBar(this);
    tab_bar_->addTab(tr("This Device"));
    tab_bar_->addTab(host_title);
    connect(tab_bar_, &TabBar::sig_currentChanged, this, &FileTransferWindow::setActivePanel);

    QWidget* panels = new QWidget(this);
    panels_layout_ = new QHBoxLayout(panels);
    panels_layout_->setContentsMargins(0, 0, 0, 0);
    panels_layout_->addWidget(local_panel_, 1);
    panels_layout_->addWidget(remote_panel_, 1);

    // The panels are shown only while the session is connected.
    session_page_ = new QWidget(this);
    QVBoxLayout* session_layout = new QVBoxLayout(session_page_);
    session_layout->setContentsMargins(0, 0, 0, 0);
    session_layout->setSpacing(0);
    session_layout->addWidget(panels, 1);
    session_layout->addWidget(tab_bar_);

    stack_->addWidget(status_widget_);
    stack_->addWidget(session_page_);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(app_bar_);
    layout->addWidget(stack_, 1);

    initPanel(local_panel_, FileTask::Target::LOCAL);
    initPanel(remote_panel_, FileTask::Target::REMOTE);

    applyLayout();
    start();
}

//--------------------------------------------------------------------------------------------------
FileTransferWindow::~FileTransferWindow() = default;

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    applyLayout();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onNetworkStatusChanged(NetworkWorker::Status status, const QVariant& data)
{
    if (status == NetworkWorker::Status::HOST_DISCONNECTED && session_keeper_)
        session_keeper_->release();

    onStatusChanged(status, data);

    if (status == NetworkWorker::Status::HOST_CONNECTED)
        onNetworkConnected();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onNetworkConnected()
{
    if (session_keeper_)
        session_keeper_->acquire();

    // Now the session can receive incoming messages.
    emit sig_sessionReady();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onStatusChanged(NetworkWorker::Status status, const QVariant& data)
{
    switch (status)
    {
        case NetworkWorker::Status::HOST_CONNECTING:
            setStatusText(tr("Connecting to host %1...").arg(session_state_->hostAddress()));
            break;

        case NetworkWorker::Status::HOST_CONNECTED:
            connected_ = true;
            stack_->setCurrentWidget(session_page_);
            local_panel_->refresh();
            remote_panel_->refresh();
            break;

        case NetworkWorker::Status::HOST_DISCONNECTED:
        {
            const TcpChannel::ErrorCode error_code = data.value<TcpChannel::ErrorCode>();
            if (error_code == TcpChannel::ErrorCode::ACCESS_DENIED)
            {
                forgetHostCredentials();
                setStatusText(TcpChannel::errorToString(error_code));
            }
            else if (error_code == TcpChannel::ErrorCode::KEY_CHANGED)
            {
                setStatusText(TcpChannel::errorToString(error_code));

                if (HostKeyDialog::replace(this, host_))
                {
                    worker_manager_.reset();
                    start();
                }
            }
            else
            {
                setErrorText(tr("The connection to the host has been lost."),
                             NetworkWorker::canReconnectAfter(error_code));
            }
        }
        break;

        case NetworkWorker::Status::RELAY_ERROR:
            setErrorText(data.toString(), true);
            break;

        case NetworkWorker::Status::VERSION_MISMATCH:
            setStatusText(tr("The host version is newer than the client. Please update the application."));
            break;

        default:
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onErrorOccurred(proto::file_transfer::ErrorCode /* error_code */)
{
    MessageDialog::info(this, tr("File Transfer"),
                        tr("There is no logged in user on the host. The session is unavailable."));
    emit sig_closed();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onDriveList(
    FileTask::Target target, proto::file_transfer::ErrorCode error_code,
    const proto::file_transfer::DriveList& drive_list)
{
    if (target == FileTask::Target::LOCAL)
        local_panel_->onDriveList(error_code, drive_list);
    else
        remote_panel_->onDriveList(error_code, drive_list);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onFileList(
    FileTask::Target target, proto::file_transfer::ErrorCode error_code,
    const proto::file_transfer::List& file_list)
{
    if (target == FileTask::Target::LOCAL)
        local_panel_->onFileList(error_code, file_list);
    else
        remote_panel_->onFileList(error_code, file_list);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onCreateDirectory(
    FileTask::Target target, proto::file_transfer::ErrorCode error_code)
{
    if (target == FileTask::Target::LOCAL)
        local_panel_->onCreateDirectory(error_code);
    else
        remote_panel_->onCreateDirectory(error_code);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::onReconnect()
{
    LOG(INFO) << "Reconnecting to host";
    worker_manager_.reset();
    start();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::forgetHostCredentials()
{
    if (!credentials_saved_)
        return;

    credentials_saved_ = false;

    LOG(INFO) << "Access denied. Removing the credentials saved for this host";

    if (host_.entryId() > 0)
    {
        LocalHostStore store;

        LocalHostConfig local_host;
        const Database::FindResult found = store.find(host_.entryId(), &local_host);
        if (found != Database::FindResult::FOUND)
        {
            LOG(ERROR) << "Unable to read local host" << host_.entryId() << ":" << found;
            return;
        }

        local_host.setCredentialId(0);
        local_host.setUsername(QString());
        local_host.setPassword(SecureString());

        if (!store.modify(local_host))
        {
            LOG(ERROR) << "Unable to remove credentials of local host" << host_.entryId();
            return;
        }

        RouterController::startSyncRecordExchange();
        return;
    }

    RouterHostConfig router_host;
    router_host.setHostId(stringToHostId(host_.address()));

    if (!RouterHostStore().modify(router_host))
    {
        LOG(ERROR) << "Unable to remove credentials of host" << router_host.hostId();
        return;
    }

    RouterController::startSyncRecordExchange();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::start()
{
    // When connecting with a one-time password the authorization dialog leaves the user name
    // empty, and the host registers that password under the special user "#<host_id>".
    if (host_.username().isEmpty())
        host_.setUsername(u"#" + host_.address());

    session_state_ = std::make_shared<SessionState>(
        host_, ProfileStore().hostProfile(host_), proto::peer::SESSION_TYPE_FILE_TRANSFER,
        SettingsStore().displayName());

    setStatusText(tr("Connecting..."));

    if (session_state_->isConnectionByHostId())
        fetchConnectionOffer();
    else
        startNewSession();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::fetchConnectionOffer()
{
    // The working session exists only while the record is online.
    if (RouterSession* session = RouterController::session())
    {
        requestConnectionOffer(session);
        return;
    }

    RouterController& controller = RouterController::instance();
    const RouterStatus router_status = RouterController::status();
    if (router_status == RouterStatus::OFFLINE || router_status == RouterStatus::UNREADABLE)
    {
        setErrorText(router_status == RouterStatus::UNREADABLE ?
            tr("The data of the router is damaged. Edit the router and enter it again.") :
            tr("The specified router is unavailable."), router_status == RouterStatus::OFFLINE);
        return;
    }

    // The record is logging in again (the router connection is also dropped while the app is in
    // the background); the offer is requested once it is let in.
    setStatusText(tr("Connecting to router..."));

    // Drop any previous pending wait, then subscribe again.
    disconnect(&controller, nullptr, this, nullptr);
    connect(&controller, &RouterController::sig_statusChanged, this,
        [this](RouterStatus status)
    {
        if (status != RouterStatus::ONLINE)
            return;

        disconnect(&RouterController::instance(), nullptr, this, nullptr);

        if (RouterSession* session = RouterController::session())
            requestConnectionOffer(session);
    });
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::requestConnectionOffer(RouterSession* session)
{
    session_state_->setRouterVersion(session->version());
    setStatusText(tr("Requesting connection to the host..."));

    session->requestConnection(session_state_->hostId(), session_state_->sessionType(), { this,
        [this](const proto::router::ConnectionOffer& offer)
    {
        if (offer.error_code() == proto::router::kErrorOk)
        {
            session_state_->setConnectionOffer(offer);
            startNewSession();
            return;
        }

        setErrorText(tr("Error requesting connection via router."), true);
    } });
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::startNewSession()
{
    if (!session_keeper_)
        session_keeper_ = SessionKeeper::create(this);

    worker_manager_.reset();
    worker_manager_ = std::make_unique<WorkerManager>();

    std::unique_ptr<NetworkWorker> network_worker =
        std::make_unique<NetworkWorker>(session_state_->profile().udpMethods());
    network_worker_ = network_worker.get();
    worker_manager_->add(std::move(network_worker));

    std::unique_ptr<FileWorker> file_worker = std::make_unique<FileWorker>();
    file_worker_ = file_worker.get();
    worker_manager_->add(std::move(file_worker));

    connect(this, &FileTransferWindow::sig_startConnection, network_worker_, &NetworkWorker::onStartConnection,
            Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_sessionReady, network_worker_, &NetworkWorker::onSessionReady,
            Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_sendMessage, network_worker_, &NetworkWorker::onSendMessage,
            Qt::QueuedConnection);
    connect(network_worker_, &NetworkWorker::sig_statusChanged, this, &FileTransferWindow::onNetworkStatusChanged,
            Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_errorOccurred, this, &FileTransferWindow::onErrorOccurred,
            Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_driveListReply, this, &FileTransferWindow::onDriveList,
            Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_fileListReply, this, &FileTransferWindow::onFileList,
            Qt::QueuedConnection);
    connect(file_worker_, &FileWorker::sig_createDirectoryReply, this, &FileTransferWindow::onCreateDirectory,
            Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_driveListRequest, file_worker_, &FileWorker::onDriveListRequest,
            Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_fileListRequest, file_worker_, &FileWorker::onFileListRequest,
            Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_createDirectoryRequest, file_worker_, &FileWorker::onCreateDirectoryRequest,
            Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_removeRequest, file_worker_, &FileWorker::onRemoveRequest,
            Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_transferRequest, file_worker_, &FileWorker::onTransferRequest,
            Qt::QueuedConnection);

    worker_manager_->start();

    emit sig_startConnection(session_state_);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::initPanel(FilePanelWidget* panel, FileTask::Target target)
{
    connect(panel, &FilePanelWidget::sig_driveListRequested, this, [this, target]()
    {
        emit sig_driveListRequest(target);
    });
    connect(panel, &FilePanelWidget::sig_fileListRequested, this, [this, target](const QString& path)
    {
        emit sig_fileListRequest(target, path);
    });
    connect(panel, &FilePanelWidget::sig_createDirectoryRequested, this, [this, target](const QString& path)
    {
        emit sig_createDirectoryRequest(target, path);
    });
    connect(panel, &FilePanelWidget::sig_sendRequested, this, [this, panel](const QList<FileTransfer::Item>& items)
    {
        sendItems(panel, items);
    });
    connect(panel, &FilePanelWidget::sig_removeRequested, this, [this, panel](const FileRemover::TaskList& items)
    {
        removeItems(panel, items);
    });
    connect(panel, &FilePanelWidget::sig_pathChanged, this, [this, panel](const QString& path)
    {
        // A folder open on one side is the destination the other side can send into.
        FilePanelWidget* other = (panel == local_panel_) ? remote_panel_ : local_panel_;
        other->setTransferAllowed(!path.isEmpty());
    });
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::sendItems(FilePanelWidget* sender, const QList<FileTransfer::Item>& items)
{
    FilePanelWidget* other = (sender == local_panel_) ? remote_panel_ : local_panel_;
    const QString target_path = other->currentPath();

    if (target_path.isEmpty())
    {
        MessageDialog::info(this, tr("File Transfer"),
                            tr("Open a destination folder on the other side first."));
        return;
    }

    const FileTransfer::Type type = (sender == local_panel_) ?
        FileTransfer::Type::UPLOADER : FileTransfer::Type::DOWNLOADER;

    FileTransfer* transfer = new FileTransfer(type, sender->currentPath(), target_path, items);
    transfer->moveToThread(file_worker_->thread());

    FileProgressSheet* progress = new FileProgressSheet(tr("File Transfer"), this);
    progress->setAttribute(Qt::WA_DeleteOnClose);

    connect(transfer, &FileTransfer::sig_progressChanged, progress,
            [progress](int total, int /* current */) { progress->setProgress(total); }, Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_currentItemChanged, progress,
            [progress](const QString& source, const QString& /* target */)
    {
        progress->setCurrentItem(source);
    }, Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_currentSpeedChanged, progress,
            &FileProgressSheet::setSpeed, Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_transferAction, transfer, &FileTransfer::setAction,
            Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_errorOccurred, this, [this](const FileTransfer::Error& error)
    {
        // MVP: overwrite on conflict, skip other errors, to keep the queue moving without prompting.
        const FileTransfer::Error::Action action =
            (error.type() == FileTransfer::Error::Type::ALREADY_EXISTS) ?
                FileTransfer::Error::ACTION_REPLACE_ALL : FileTransfer::Error::ACTION_SKIP_ALL;
        emit sig_transferAction(error.type(), action);
    }, Qt::QueuedConnection);
    // The sheet is WA_DeleteOnClose and the user can dismiss it before the transfer finishes, so
    // it must be closed via its own connection (auto-broken on delete), not a captured pointer.
    connect(transfer, &FileTransfer::sig_finished, progress, &FileProgressSheet::close,
            Qt::QueuedConnection);
    connect(transfer, &FileTransfer::sig_finished, this, [this]()
    {
        local_panel_->refresh();
        remote_panel_->refresh();
    }, Qt::QueuedConnection);
    connect(progress, &FileProgressSheet::sig_cancel, transfer, &FileTransfer::stop, Qt::QueuedConnection);

    emit sig_transferRequest(transfer);
    progress->show();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::removeItems(FilePanelWidget* sender, const FileRemover::TaskList& items)
{
    FileRemover* remover = new FileRemover(sender->target(), items);
    remover->moveToThread(file_worker_->thread());

    FileProgressSheet* progress = new FileProgressSheet(tr("Deleting"), this);
    progress->setAttribute(Qt::WA_DeleteOnClose);

    connect(remover, &FileRemover::sig_progressChanged, progress,
            [progress](const QString& name, int percentage)
    {
        progress->setCurrentItem(name);
        progress->setProgress(percentage);
    }, Qt::QueuedConnection);
    connect(this, &FileTransferWindow::sig_removeAction, remover, &FileRemover::setAction,
            Qt::QueuedConnection);
    connect(remover, &FileRemover::sig_errorOccurred, this,
            [this](const QString& /* path */, proto::file_transfer::ErrorCode /* error_code */,
                   quint32 /* available_actions */)
    {
        // MVP: skip on error so a single failure does not stall the queue.
        emit sig_removeAction(FileRemover::ACTION_SKIP_ALL);
    }, Qt::QueuedConnection);
    // The sheet is WA_DeleteOnClose and the user can dismiss it before the removal finishes, so
    // it must be closed via its own connection (auto-broken on delete), not a captured pointer.
    connect(remover, &FileRemover::sig_finished, progress, &FileProgressSheet::close,
            Qt::QueuedConnection);
    connect(remover, &FileRemover::sig_finished, this, [sender]()
    {
        sender->refresh();
    }, Qt::QueuedConnection);
    connect(progress, &FileProgressSheet::sig_cancel, remover, &FileRemover::stop, Qt::QueuedConnection);

    emit sig_removeRequest(remover);
    progress->show();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::setActivePanel(int index)
{
    active_panel_ = index;
    applyLayout();
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::applyLayout()
{
    // Landscape shows both panels side by side; portrait shows one at a time with the switcher.
    const bool landscape = width() > height();

    tab_bar_->setVisible(!landscape);

    if (landscape)
    {
        local_panel_->setVisible(true);
        remote_panel_->setVisible(true);
    }
    else
    {
        local_panel_->setVisible(active_panel_ == 0);
        remote_panel_->setVisible(active_panel_ == 1);
    }

    tab_bar_->setCurrentIndex(active_panel_);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::setStatusText(const QString& text)
{
    status_widget_->setText(text);
    stack_->setCurrentWidget(status_widget_);
}

//--------------------------------------------------------------------------------------------------
void FileTransferWindow::setErrorText(const QString& text, bool can_reconnect)
{
    setStatusText(text);
    status_widget_->setReconnectVisible(can_reconnect);
}
