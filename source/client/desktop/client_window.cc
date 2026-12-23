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

#include "client/desktop/client_window.h"

#include <QAction>
#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QMetaMethod>
#include <QMoveEvent>
#include <QTimer>

#include "base/auto_qpointer.h"
#include "base/logging.h"
#include "base/version_constants.h"
#include "base/peer/host_id.h"
#include "base/threading/worker.h"
#include "client/session_keeper.h"
#include "client/desktop/authorization_dialog.h"
#include "client/desktop/status_overlay.h"
#include "client/router/router_controller.h"
#include "client/storage/host_key_store.h"
#include "client/storage/local_host_store.h"
#include "client/storage/router_host_store.h"
#include "client/workers/network_worker.h"
#include "common/desktop/msg_box.h"
#include "common/desktop/router_error.h"
#include "common/desktop/session_type.h"
#include "proto/peer.h"
#include "proto/router_client.h"
#include "proto/router_constants.h"

namespace {

constexpr MilliSeconds kDragPollInterval{ 50 };
const Seconds kReconnectRetryDelay { 5 };
const Minutes kReconnectBudget { 5 };
const char kGeometryKey[] = "geometry";

//--------------------------------------------------------------------------------------------------
qint64 nextClientId()
{
    static qint64 last_client_id = 0;
    return ++last_client_id;
}

//--------------------------------------------------------------------------------------------------
std::optional<std::pair<QString, SecureString>> storedCredentials(const HostConfig& host)
{
    if (!host.hasPermanentId())
        return std::nullopt;

    return host.entryId() > 0 ?
        LocalHostStore().credentials(host.entryId()) :
        RouterHostStore().credentials(stringToHostId(host.address()));
}

} // namespace

//--------------------------------------------------------------------------------------------------
ClientWindow::ClientWindow(proto::peer::SessionType session_type, QWidget* parent)
    : QWidget(parent),
      client_id_(nextClientId()),
      session_type_(session_type),
      drag_poll_timer_(new QTimer(this)),
      reconnect_timeout_timer_(new QTimer(this)),
      reconnect_retry_timer_(new QTimer(this))
{
    LOG(INFO) << "Ctor";

    // Overlay that displays the connection status on top of the session UI.
    status_overlay_ = new StatusOverlay(this);

    // Closing the status overlay closes the session window.
    connect(status_overlay_, &StatusOverlay::sig_closeRequested, this, &ClientWindow::close);
    connect(status_overlay_, &StatusOverlay::sig_reconnectRequested, this, &ClientWindow::onReconnect);

    drag_poll_timer_->setInterval(kDragPollInterval);
    connect(drag_poll_timer_, &QTimer::timeout, this, &ClientWindow::onDragPoll);

    reconnect_timeout_timer_->setSingleShot(true);
    connect(reconnect_timeout_timer_, &QTimer::timeout, this, [this]()
    {
        reconnect_retry_timer_->stop();
        session_state_->setReconnecting(false);
        session_state_->setAutoReconnect(false);
        onErrorOccurred(tr("Timeout waiting for reconnection to host."), true);
    });

    reconnect_retry_timer_->setSingleShot(true);
    reconnect_retry_timer_->setInterval(kReconnectRetryDelay);
    connect(reconnect_retry_timer_, &QTimer::timeout, this, [this]()
    {
        if (session_state_->isConnectionByHostId())
            fetchConnectionOffer();
        else
            startNewSession();
    });

    createSessionConnectActions();
}

//--------------------------------------------------------------------------------------------------
ClientWindow::~ClientWindow()
{
    LOG(INFO) << "Dtor";

    if (session_keeper_)
        session_keeper_->release();
}

//--------------------------------------------------------------------------------------------------
bool ClientWindow::connectToHost(HostConfig host, const ProfileConfig& profile, const QString& display_name)
{
    LOG(INFO) << "Connecting to host";
    setClientTitle(host, session_type_);

    std::optional<std::pair<QString, SecureString>> credentials = storedCredentials(host);
    if (credentials.has_value())
    {
        LOG(INFO) << "Using stored credentials of host" << host.address();
        host.setUsername(credentials->first);
        host.setPassword(credentials->second);
    }

    if (host.username().isEmpty() || host.password().isEmpty())
    {
        LOG(INFO) << "Empty user name or password";

        if (!askCredentials(&host))
            return false;
    }

    startConnection(host, profile, display_name);
    return true;
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::fetchConnectionOffer()
{
    reconnect_retry_timer_->stop();

    // If auto-reconnect was disabled (e.g. Client's reconnect timeout elapsed), stop trying.
    if (session_state_->isReconnecting() && !session_state_->isAutoReconnect())
        return;

    RouterSession* session = RouterController::session();
    if (!session)
    {
        const RouterStatus router_status = RouterController::status();
        const bool logging_in =
            router_status == RouterStatus::CONNECTING || router_status == RouterStatus::TWO_FACTOR;

        if (!RouterController::instance() ||
            (logging_in && isSignalConnected(QMetaMethod::fromSignal(&ClientWindow::sig_routerRequired))))
        {
            if (!session_state_->isReconnecting())
                status_overlay_->setProgress(tr("Requesting connection to the host..."));

            emit sig_routerRequired(true);
            return;
        }

        // No context at all means the database holds no router; one that is logging in is just
        // not online yet.
        if (router_status == RouterStatus::OFFLINE)
            onErrorOccurred(tr("The specified router is unavailable."), true);
        else if (router_status == RouterStatus::UNREADABLE)
            onErrorOccurred(tr("The data of the router is damaged. Edit the router and enter it again."), false);
        else
            onErrorOccurred(tr("The specified router is offline."), true);
        return;
    }

    session_state_->setRouterVersion(session->version());

    if (!session_state_->isReconnecting())
        status_overlay_->setProgress(tr("Requesting connection to the host..."));

    emit sig_routerRequired(true);

    session->requestConnection(session_state_->hostId(), session_state_->sessionType(), { this,
        [this](const proto::router::ConnectionOffer& offer)
    {
        if (offer.error_code() == proto::router::kErrorOk)
        {
            if (!session_state_->isReconnecting())
                status_overlay_->setProgress(tr("Connection offer received."));

            session_state_->setConnectionOffer(offer);
            emit sig_routerRequired(false);
            startNewSession();
            return;
        }

        if (offer.error_code() == proto::router::kErrorHostOffline &&
            session_state_->isReconnecting())
        {
            reconnect_retry_timer_->start();
            return;
        }

        onErrorOccurred(tr("Error requesting connection via router.") + ' ' +
                        routerErrorText(offer.error_code()), true);
    } });
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::setTabbedMode(bool /* tabbed */)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
QList<QPair<Tab::ActionRole, QList<QAction*>>> ClientWindow::tabActionGroups() const
{
    return {{ Tab::ActionRole::ACTION, session_connect_actions_ }};
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::applySettings()
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
QVariantMap ClientWindow::saveState() const
{
    QVariantMap state;
    state.insert(kGeometryKey, isWindow() ? saveGeometry() : window_geometry_);
    return state;
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::restoreState(const QVariantMap& state)
{
    window_geometry_ = state.value(kGeometryKey).toByteArray();
    if (isWindow())
        restoreGeometry(window_geometry_);
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onErrorOccurred(const QString& message, bool can_reconnect)
{
    onInternalReset();
    status_overlay_->setError(message, can_reconnect);
    emit sig_routerRequired(false);
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::addWorker(std::unique_ptr<Worker> worker)
{
    worker_manager_->add(std::move(worker));
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::sendMessage(quint8 channel_id, const QByteArray& buffer)
{
    emit sig_sendMessage(channel_id, buffer);
}

//--------------------------------------------------------------------------------------------------
NetworkWorker* ClientWindow::networkWorker() const
{
    return network_worker_;
}

//--------------------------------------------------------------------------------------------------
qint64 ClientWindow::osCredentialId() const
{
    const HostConfig& host = session_state_->host();
    if (!host.hasPermanentId())
        return 0;

    if (host.entryId() > 0)
    {
        LocalHostConfig local_host;
        if (LocalHostStore().find(host.entryId(), &local_host) != Database::FindResult::FOUND)
            return 0;

        return local_host.osCredentialId();
    }

    RouterHostConfig router_host;
    if (RouterHostStore().find(stringToHostId(host.address()), &router_host) != Database::FindResult::FOUND)
        return 0;

    return router_host.osCredentialId();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::setOsCredentialId(qint64 credential_id)
{
    const HostConfig& host = session_state_->host();
    if (!host.hasPermanentId())
        return;

    const bool saved = host.entryId() > 0 ?
        LocalHostStore().setOsCredentialId(host.entryId(), credential_id) :
        RouterHostStore().setOsCredentialId(stringToHostId(host.address()), credential_id);
    if (!saved)
    {
        LOG(ERROR) << "Unable to save the operating system credentials of the host";
        return;
    }

    RouterController::startSyncRecordExchange();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::closeEvent(QCloseEvent* /* event */)
{
    LOG(INFO) << "Close event";
    drag_poll_timer_->stop();
    worker_manager_.reset();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::moveEvent(QMoveEvent* event)
{
    QWidget::moveEvent(event);

    // Drag detection only makes sense when this widget is acting as a top-level window (i.e. the
    // session is currently detached from the tab bar). When embedded as a child, moveEvent fires
    // from layout repositioning and must be ignored.
    if (window() != this)
        return;

    if (drag_poll_timer_->isActive())
        return;

    if (!(QGuiApplication::mouseButtons() & Qt::LeftButton))
        return;

    drag_poll_timer_->start();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onStatusChanged(NetworkWorker::Status status, const QVariant& data)
{
    LOG(INFO) << "Client status changed:" << status;

    switch (status)
    {
        case NetworkWorker::Status::STARTED:
            status_overlay_->setProgress(tr("Session started."));
            break;

        case NetworkWorker::Status::RELAY_ERROR:
            onErrorOccurred(data.toString(), true);
            break;

        case NetworkWorker::Status::HOST_CONNECTING:
        {
            if (session_state_->isConnectionByHostId())
            {
                status_overlay_->setProgress(
                    tr("Connecting to host %1...").arg(session_state_->hostAddress()));
            }
            else
            {
                status_overlay_->setProgress(tr("Connecting to host %1:%2...")
                    .arg(session_state_->hostAddress()).arg(session_state_->hostPort()));
            }
        }
        break;

        case NetworkWorker::Status::HOST_CONNECTED:
            status_overlay_->hide();
            reconnect_timeout_timer_->stop();
            break;

        case NetworkWorker::Status::HOST_DISCONNECTED:
        {
            if (data.canConvert<TcpChannel::ErrorCode>())
            {
                TcpChannel::ErrorCode error_code = data.value<TcpChannel::ErrorCode>();

                if (error_code == TcpChannel::ErrorCode::ACCESS_DENIED)
                    forgetRefusedCredentials();

                onErrorOccurred(TcpChannel::errorToString(error_code), NetworkWorker::canReconnectAfter(error_code));

                if (error_code == TcpChannel::ErrorCode::ACCESS_DENIED)
                {
                    reconnect_timeout_timer_->stop();
                    askCredentialsAgain();
                }
                else if (error_code == TcpChannel::ErrorCode::KEY_CHANGED)
                {
                    reconnect_timeout_timer_->stop();
                    askHostKeyReplacement();
                }
            }
            else
            {
                LOG(ERROR) << "Unable to convert error code";
            }
        }
        break;

        case NetworkWorker::Status::WAIT_FOR_HOST:
            onErrorOccurred(tr("Host is unavailable yet. Waiting to reconnect..."), false);
            if (!session_state_->isAutoReconnect())
                break;
            // First disconnect in this auto-reconnect cycle: arm the overall timeout. Subsequent
            // WAIT_FOR_HOST signals during the same cycle keep the deadline rolling.
            if (!reconnect_timeout_timer_->isActive())
                reconnect_timeout_timer_->start(kReconnectBudget);
            reconnect_retry_timer_->start();
            break;

        case NetworkWorker::Status::VERSION_MISMATCH:
        {
            QString host_version = session_state_->hostVersion().toString();
            QString client_version = kCurrentVersion.toString();

            onErrorOccurred(tr("The Host version is newer than the Client version (%1 > %2). "
                               "Please update the application.").arg(host_version, client_version), false);
        }
        break;

        default:
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onDragPoll()
{
    if (QGuiApplication::mouseButtons() & Qt::LeftButton)
    {
        emit sig_dragMove(QCursor::pos());
        return;
    }

    drag_poll_timer_->stop();
    emit sig_dragFinished(QCursor::pos());
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onNetworkStatusChanged(NetworkWorker::Status status, const QVariant& data)
{
    if (status == NetworkWorker::Status::HOST_DISCONNECTED)
    {
        if (session_keeper_)
            session_keeper_->release();
    }

    onStatusChanged(status, data);

    if (status == NetworkWorker::Status::HOST_CONNECTED)
        onNetworkConnected();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onNetworkConnected()
{
    if (session_keeper_)
        session_keeper_->acquire();

    // Set up the session and show the window.
    onSessionStarted();

    // Now the session will receive incoming messages.
    emit sig_sessionReady();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onReconnect()
{
    LOG(INFO) << "[ACTION] Reconnecting to host";
    reconnect_timeout_timer_->stop();
    connectToHost(session_state_->host(), session_state_->profile(), session_state_->displayName());
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::saveHostCredentials(const HostConfig& host, qint64 credential_id)
{
    const QString username = credential_id > 0 ? QString() : host.username();
    const SecureString password = credential_id > 0 ? SecureString() : host.password();

    if (host.entryId() > 0)
    {
        LocalHostStore store;

        LocalHostConfig local_host;
        const Database::FindResult found = store.find(host.entryId(), &local_host);
        if (found != Database::FindResult::FOUND)
        {
            LOG(ERROR) << "Unable to read local host" << host.entryId() << ":" << found;
            return;
        }

        local_host.setCredentialId(credential_id);
        local_host.setUsername(username);
        local_host.setPassword(password);

        if (!store.modify(local_host))
        {
            LOG(ERROR) << "Unable to save credentials of local host" << host.entryId();
            return;
        }

        RouterController::startSyncRecordExchange();
        return;
    }

    const HostId host_id = stringToHostId(host.address());

    RouterHostConfig credentials;
    credentials.setHostId(host_id);
    credentials.setCredentialId(credential_id);
    credentials.setUsername(username);
    credentials.setPassword(password);

    RouterHostStore store;

    RouterHostConfig stored;
    const Database::FindResult found = store.find(host_id, &stored);
    if (found == Database::FindResult::FAILED)
    {
        LOG(ERROR) << "Unable to read the credentials of host" << host_id;
        return;
    }

    bool saved = false;

    if (found == Database::FindResult::NOT_FOUND)
        saved = store.add(credentials);
    else
        saved = store.modify(credentials);

    if (!saved)
    {
        LOG(ERROR) << "Unable to save credentials of host" << host_id;
        return;
    }

    RouterController::startSyncRecordExchange();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::forgetRefusedCredentials()
{
    if (!credentials_saved_)
        return;

    credentials_saved_ = false;

    const HostConfig& host = session_state_->host();

    LOG(INFO) << "Access denied. Removing the credentials saved for this host";

    if (host.entryId() > 0)
    {
        LocalHostStore store;

        LocalHostConfig local_host;
        const Database::FindResult found = store.find(host.entryId(), &local_host);
        if (found != Database::FindResult::FOUND)
        {
            LOG(ERROR) << "Unable to read local host" << host.entryId() << ":" << found;
            return;
        }

        local_host.setCredentialId(0);
        local_host.setUsername(QString());
        local_host.setPassword(SecureString());

        if (!store.modify(local_host))
        {
            LOG(ERROR) << "Unable to remove credentials of local host" << host.entryId();
            return;
        }

        RouterController::startSyncRecordExchange();
        return;
    }

    RouterHostConfig router_host;
    router_host.setHostId(stringToHostId(host.address()));

    if (!RouterHostStore().modify(router_host))
    {
        LOG(ERROR) << "Unable to remove credentials of host" << router_host.hostId();
        return;
    }

    RouterController::startSyncRecordExchange();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::setClientTitle(const HostConfig& host, proto::peer::SessionType session_type)
{
    QString session_name = sessionName(session_type);
    QString computer_name = host.name().isEmpty() ? host.address() : host.name();

    setWindowTitle(QString("%1 - %2").arg(computer_name, session_name));
}

//--------------------------------------------------------------------------------------------------
bool ClientWindow::askCredentials(HostConfig* host)
{
    const bool can_save_credentials = host->hasPermanentId();

    AutoQPointer<AuthorizationDialog> auth_dialog(
        new AuthorizationDialog(window()->isVisible() ? this : nullptr));

    auth_dialog->setOneTimePasswordEnabled(isHostId(host->address()));
    auth_dialog->setOneTimePasswordOnly(host->isPortable());
    auth_dialog->setSaveCredentialsVisible(can_save_credentials);
    auth_dialog->setUserName(host->username());
    auth_dialog->setPassword(host->password());

    if (auth_dialog->exec() == AuthorizationDialog::Rejected)
    {
        LOG(INFO) << "Authorization rejected by user";
        return false;
    }

    host->setUsername(auth_dialog->userName());
    host->setPassword(auth_dialog->password());

    if (can_save_credentials && auth_dialog->isSaveCredentialsChecked() && !host->username().isEmpty())
    {
        saveHostCredentials(*host, auth_dialog->credentialId());
        credentials_saved_ = true;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::askCredentialsAgain()
{
    HostConfig host = session_state_->host();

    // Stored credentials are changed in the host editor, not here.
    const std::optional<std::pair<QString, SecureString>> stored = storedCredentials(host);
    if (stored.has_value() && !stored->first.isEmpty())
        return;

    if (host.username().startsWith(u'#'))
        host.setUsername(QString());
    host.setPassword(SecureString());

    if (!askCredentials(&host))
        return;

    startConnection(host, session_state_->profile(), session_state_->displayName());
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::askHostKeyReplacement()
{
    const HostConfig host = session_state_->host();
    const QString name = host.name().isEmpty() ? host.address() : host.name();

    const QString text =
        tr("The key of host %1 does not match the key saved at the first connection.\n\n"
           "This happens when the host is reinstalled or its keys are recreated. Otherwise someone "
           "may be impersonating the host to intercept the connection and your password.\n\n"
           "Replace the saved key and connect?").arg(name);

    if (MsgBox::question(this, text) != MsgBox::Yes)
    {
        LOG(INFO) << "[ACTION] Replacing the host key rejected";
        return;
    }

    LOG(INFO) << "[ACTION] Replacing the host key";

    if (!HostKeyStore().remove(host))
    {
        MsgBox::warning(this, tr("Failed to replace the key of the host."));
        return;
    }

    startConnection(host, session_state_->profile(), session_state_->displayName());
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::startConnection(HostConfig host, const ProfileConfig& profile, const QString& display_name)
{
    // When connecting with a one-time password, the username must be in the following format: #host_id.
    if (host.username().isEmpty())
    {
        LOG(INFO) << "User name is empty. Connection by ID";
        host.setUsername(u"#" + host.address());
    }

    session_state_ = std::make_shared<SessionState>(host, profile, session_type_, display_name);

    LOG(INFO) << "Start client";
    if (session_state_->isConnectionByHostId())
        fetchConnectionOffer();
    else
        startNewSession();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::startNewSession()
{
    reconnect_retry_timer_->stop();

    if (!session_keeper_)
        session_keeper_ = SessionKeeper::create(this);

    worker_manager_.reset();
    worker_manager_ = std::make_unique<WorkerManager>();

    std::unique_ptr<NetworkWorker> network_worker =
        std::make_unique<NetworkWorker>(session_state_->profile().udpMethods());
    network_worker_ = network_worker.get();
    worker_manager_->add(std::move(network_worker));

    onRegisterWorkers();

    connect(this, &ClientWindow::sig_startConnection, network_worker_, &NetworkWorker::onStartConnection,
            Qt::QueuedConnection);
    connect(this, &ClientWindow::sig_sessionReady, network_worker_, &NetworkWorker::onSessionReady,
            Qt::QueuedConnection);
    connect(this, &ClientWindow::sig_sendMessage, network_worker_, &NetworkWorker::onSendMessage,
            Qt::QueuedConnection);

    connect(network_worker_, &NetworkWorker::sig_statusChanged, this, &ClientWindow::onNetworkStatusChanged,
            Qt::QueuedConnection);

    worker_manager_->start();

    emit sig_startConnection(session_state_);
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::createSessionConnectActions()
{
    static const proto::peer::SessionType kOrder[] = {
        proto::peer::SESSION_TYPE_DESKTOP,
        proto::peer::SESSION_TYPE_TERMINAL,
        proto::peer::SESSION_TYPE_FILE_TRANSFER,
        proto::peer::SESSION_TYPE_SYSTEM_INFO,
        proto::peer::SESSION_TYPE_CHAT
    };

    for (proto::peer::SessionType type : kOrder)
    {
        if (type == session_type_)
            continue;

        QAction* action = new QAction(sessionIcon(type), sessionName(type), this);
        action->setData(QVariant::fromValue(static_cast<int>(type)));
        connect(action, &QAction::triggered, this, [this, type]()
        {
            emit sig_connectRequested(sessionState()->host(), type);
        });
        session_connect_actions_.append(action);
    }
}
