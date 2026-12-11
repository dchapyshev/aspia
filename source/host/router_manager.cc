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

#include "host/router_manager.h"

#include <QJsonDocument>
#include <QJsonObject>

#include "base/logging.h"
#include "base/serialization.h"
#include "base/sys_info.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/password_generator.h"
#include "base/crypto/secure_byte_array.h"
#include "base/net/net_utils.h"
#include "base/net/tcp_channel_proxy.h"
#include "base/peer/client_authenticator.h"
#include "base/peer/relay_peer_manager.h"
#include "base/peer/server_authenticator.h"
#include "base/threading/worker.h"
#include "host/database.h"
#include "host/host_storage.h"
#include "host/system_settings.h"
#include "proto/key_exchange.h"
#include "proto/router_constants.h"
#include "proto/router_host.h"

namespace {

const Seconds kReconnectTimeout{ 10 };
const Minutes kTelemetryInterval{ 1 };
const Minutes kCountCheckInterval{ 30 };

const qsizetype kX25519PublicKeySize = 32;

} // namespace

//--------------------------------------------------------------------------------------------------
RouterManager::RouterManager(std::unique_ptr<ConfigProvider> config, QObject* parent)
    : QObject(parent),
      config_(std::move(config)),
      peer_manager_(new RelayPeerManager(this)),
      user_list_(config_->createUserList()),
      mlkem_seed_(config_->mlkemSeed())
{
    LOG(INFO) << "Ctor";

    connect(peer_manager_, &RelayPeerManager::sig_newPeerConnected,
            this, &RouterManager::onNewPeerConnected);
    connect(peer_manager_, &RelayPeerManager::sig_errorOccurred,
            this, [this](const QString& username)
    {
        if (username.isEmpty() || config_->isPortable())
            return;

        HostStorage().registerFailedLogin();
        onTelemetryChanged();
    });
    connect(Worker::current(), &Worker::sig_tick, this, &RouterManager::onTimer);
}

//--------------------------------------------------------------------------------------------------
RouterManager::~RouterManager()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
// static
bool RouterManager::isValidPublicKey(const QByteArray& public_key)
{
    if (public_key.size() == kX25519PublicKeySize)
        return true;

    QByteArray ciphertext;
    return !MlkemKeyPair::encapsulate(public_key, &ciphertext).isEmpty();
}

//--------------------------------------------------------------------------------------------------
bool RouterManager::hasReadyConnections() const
{
    return !channels_.isEmpty();
}

//--------------------------------------------------------------------------------------------------
std::optional<RouterManager::ReadyConnection> RouterManager::nextReadyConnection()
{
    if (channels_.isEmpty())
        return std::nullopt;

    ReadyConnection ready = channels_.takeFirst();
    ready.tcp_channel->setParent(nullptr);
    return ready;
}

//--------------------------------------------------------------------------------------------------
void RouterManager::start()
{
    onSettingsChanged();
    connectToRouter();
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onSettingsChanged()
{
    Address new_address = config_->routerAddress();
    QByteArray new_public_key = config_->routerPublicKey();
    ProxySettings new_proxy = config_->proxySettings();

    // Check if the connection parameters have changed.
    if (router_address_ != new_address || public_key_ != new_public_key || proxy_ != new_proxy)
    {
        router_address_ = new_address;
        public_key_ = new_public_key;
        proxy_ = new_proxy;

        if (tcp_channel_)
        {
            tcp_channel_->disconnect(this);
            tcp_channel_.reset();
        }

        connectToRouter();
    }

    if (!config_->oneTimePassword())
    {
        LOG(INFO) << "One-time password is disabled";
        password_expire_time_ = TimePoint::max();
        one_time_password_.clear();
        user_list_->setOneTimeUser(User());
    }
    else
    {
        LOG(INFO) << "One-time password is enabled";

        if (one_time_password_.isEmpty())
            renewOneTimePassword();
        else
            user_list_->setOneTimeUser(createOneTimeUser());
    }

    emit sig_credentialsChanged(host_id_, one_time_password_);
    onTelemetryChanged();
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onOneTimeSessionsChanged(quint32 one_time_sessions)
{
    one_time_sessions_ = one_time_sessions;
    onSettingsChanged();
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onNewOneTimePassword()
{
    if (!config_->oneTimePassword())
    {
        LOG(INFO) << "One-time password is disabled";
        return;
    }

    renewOneTimePassword();
    emit sig_credentialsChanged(host_id_, one_time_password_);
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onUserSessionAttached()
{
    emit sig_routerStateChanged(router_state_);
    emit sig_credentialsChanged(host_id_, one_time_password_);
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onTelemetryChanged()
{
    telemetry_outdated_ = true;
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onTcpReady()
{
    DCHECK(tcp_channel_);

    LOG(INFO) << "Connection to the router is established";
    routerStateChanged(proto::user::RouterState::CONNECTED);

    if (!config_->isPortable())
    {
        HostStorage storage;
        storage.registerRouterConnect();
        storage.setRouterVersion(tcp_channel_->peerVersion());
        onTelemetryChanged();
    }

    const QByteArray mlkem_public_key = QByteArray::fromStdString(tcp_channel_->peerMlkemPublicKey());
    if (!mlkem_public_key.isEmpty())
    {
        if (config_->setRouterPublicKey(mlkem_public_key))
        {
            LOG(INFO) << "Router ML-KEM key received";
            public_key_ = mlkem_public_key;
        }
        else
        {
            LOG(ERROR) << "Unable to save router ML-KEM key";
        }
    }

    // Now the session will receive incoming messages.
    reconnect_time_ = TimePoint::max();
    tcp_channel_->setPaused(false);
    hostIdRequest();
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onTcpErrorOccurred(TcpChannel::ErrorCode error_code)
{
    LOG(INFO) << "Connection to the router is lost:" << error_code;

    if (tcp_channel_)
    {
        tcp_channel_->disconnect();
        tcp_channel_.reset();
    }

    // The host is not reachable by the assigned ID until the connection is restored and the router
    // re-assigns it, so report the credentials as unavailable.
    host_id_ = kInvalidHostId;
    emit sig_credentialsChanged(host_id_, one_time_password_);

    routerStateChanged(proto::user::RouterState::FAILED);
    delayedConnectToRouter();
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onTcpMessageReceived(quint8 /* channel_id */, const QByteArray& buffer)
{
    proto::router::RouterToHost in_message;
    if (!parse(buffer, &in_message))
    {
        LOG(ERROR) << "Invalid message from router";
        return;
    }

    if (in_message.has_host_id_response())
    {
        const proto::router::HostIdResponse& host_id_response = in_message.host_id_response();
        const std::string& error_code = host_id_response.error_code();

        if (error_code == proto::router::kErrorOk)
        {
            // Continue below.
        }
        else if (error_code == proto::router::kErrorNotFound)
        {
            // The specified host is not in the router's database.
            LOG(INFO) << "Host is not in the router's database. Reset ID";

            proto::router::HostToRouter out_message;
            proto::router::HostIdRequest* host_id_request = out_message.mutable_host_id_request();
            host_id_request->set_type(proto::router::HostIdRequest::NEW_ID);
            host_id_request->set_hw_id(SysInfo::hardwareId().toStdString());

            // Send host ID request.
            LOG(INFO) << "Send ID request to router";
            tcp_channel_->send(0, serialize(out_message));
            return;
        }
        else
        {
            LOG(ERROR) << "Error code from router:" << QString::fromStdString(error_code);
            return;
        }

        host_id_ = host_id_response.host_id();
        if (host_id_ == kInvalidHostId)
        {
            LOG(ERROR) << "Invalid host ID received";
            return;
        }

        QByteArray host_key = QByteArray::fromStdString(host_id_response.key());
        if (!host_key.isEmpty())
        {
            LOG(INFO) << "New host key received";
            config_->setHostKey(host_key);
        }

        LOG(INFO) << "Host ID received:" << host_id_;

        if (!config_->isPortable())
        {
            HostStorage host_storage;
            if (host_storage.lastHostId() != host_id_)
                host_storage.setLastHostId(host_id_);
        }

        // The one-time user name is derived from the host ID ("#<id>"), so the user can only be
        // registered now that the ID is known; before this point (first connect or reconnect after
        // a connection loss) it was created invalid.
        user_list_->setOneTimeUser(createOneTimeUser());

        emit sig_credentialsChanged(host_id_, one_time_password_);
        sendTelemetry();
    }
    else if (in_message.has_connection_offer())
    {
        readConnectionOffer(in_message.connection_offer());
    }
    else if (in_message.has_host_command())
    {
        const proto::router::HostCommand& command = in_message.host_command();
        const std::string& command_name = command.command_name();

        if (command_name == "remove")
        {
            LOG(INFO) << "Remove command received";
            emit sig_removeHost();
        }
        else if (command_name == "update")
        {
            if (command.params().empty())
            {
                LOG(INFO) << "Update check command received";
                emit sig_checkUpdates();
            }
            else
            {
                readUpdateCommand(command.params());
            }
        }
        else if (command_name == "telemetry")
        {
            LOG(INFO) << "Telemetry command received";
            sendTelemetry();
        }
        else
        {
            LOG(ERROR) << "Unknown host command:" << QString::fromStdString(command_name);
        }
    }
    else
    {
        LOG(ERROR) << "Unhandled message from router";
    }
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onNewPeerConnected()
{
    LOG(INFO) << "New peer connected";
    CHECK(peer_manager_);

    while (peer_manager_->hasPendingConnections())
    {
        auto ready = peer_manager_->takePendingConnection();

        const proto::router::ConnectionOffer& offer = ready.second;
        TcpChannel* tcp_channel = ready.first;

        tcp_channel->setParent(this);

        ReadyConnection connection;
        connection.tcp_channel = ready.first;

        if (offer.has_stun_info())
        {
            const proto::router::StunServerInfo& stun_info = offer.stun_info();
            if (stun_info.version() != 1)
            {
                LOG(INFO) << "Unsupported stun server version";
            }
            else
            {
                connection.stun_host = QString::fromStdString(stun_info.host());
                connection.stun_port = stun_info.port();

                // An empty string means that the router address should be used.
                if (connection.stun_host.isEmpty())
                    connection.stun_host = router_address_.host();
            }
        }

        channels_.emplace_back(std::move(connection));
    }

    emit sig_clientConnected();
}

//--------------------------------------------------------------------------------------------------
void RouterManager::onTimer(TimePoint now)
{
    if (tcp_channel_)
        tcp_channel_->tick(now);

    if (now >= password_expire_time_)
        onNewOneTimePassword();

    if (now >= reconnect_time_)
    {
        reconnect_time_ = TimePoint::max();
        connectToRouter();
    }

    // The counts over the last 7 days drop while the service runs.
    if (now >= count_check_time_)
    {
        count_check_time_ = now + kCountCheckInterval;

        HostStorage storage;
        if (storage.serviceStartCount() != service_start_count_ ||
            storage.successfulLoginCount() != successful_login_count_ ||
            storage.failedLoginCount() != failed_login_count_ ||
            storage.routerConnectCount() != router_connect_count_)
        {
            onTelemetryChanged();
        }
    }

    if (telemetry_outdated_ && now >= next_telemetry_time_)
        sendTelemetry();
}

//--------------------------------------------------------------------------------------------------
void RouterManager::connectToRouter()
{
    LOG(INFO) << "Connecting to router...";

    if (tcp_channel_)
    {
        LOG(ERROR) << "TCP channel is already connected";
        return;
    }

    ClientAuthenticator* authenticator = new ClientAuthenticator();

    authenticator->setIdentify(public_key_.size() == kX25519PublicKeySize ?
        proto::key_exchange::IDENTIFY_ANONYMOUS_V0 : proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    authenticator->setPeerPublicKey(public_key_);
    authenticator->setSessionType(proto::router::SESSION_TYPE_HOST);

    tcp_channel_ = TcpChannelProxy::create(TcpChannel::Type::DIRECT, proxy_, authenticator, this);

    connect(tcp_channel_, &TcpChannel::sig_authenticated, this, &RouterManager::onTcpReady);
    connect(tcp_channel_, &TcpChannel::sig_errorOccurred, this, &RouterManager::onTcpErrorOccurred);
    connect(tcp_channel_, &TcpChannel::sig_messageReceived, this, &RouterManager::onTcpMessageReceived);

    routerStateChanged(proto::user::RouterState::CONNECTING);
    tcp_channel_->connectTo(router_address_.host(), router_address_.port());
}

//--------------------------------------------------------------------------------------------------
void RouterManager::delayedConnectToRouter()
{
    LOG(INFO) << "Reconnect after" << kReconnectTimeout.count() << "seconds";
    reconnect_time_ = Clock::now() + kReconnectTimeout;
}

//--------------------------------------------------------------------------------------------------
void RouterManager::routerStateChanged(proto::user::RouterState::State state)
{
    LOG(INFO) << "Router state changed:" << state;

    router_state_.set_state(state);
    router_state_.set_host_name(router_address_.host().toStdString());
    router_state_.set_host_port(router_address_.port());

    emit sig_routerStateChanged(router_state_);
}

//--------------------------------------------------------------------------------------------------
void RouterManager::hostIdRequest()
{
    LOG(INFO) << "Started ID request for session";

    if (!tcp_channel_ || !tcp_channel_->isAuthenticated())
    {
        LOG(INFO) << "No active connection to the router";
        return;
    }

    QByteArray host_key = config_->hostKey();

    proto::router::HostToRouter message;
    proto::router::HostIdRequest* host_id_request = message.mutable_host_id_request();
    host_id_request->set_hw_id(SysInfo::hardwareId().toStdString());

    if (host_key.isEmpty())
    {
        LOG(INFO) << "Host key is empty. Request for a new ID";
        host_id_request->set_type(proto::router::HostIdRequest::NEW_ID);
        host_id_request->set_portable(config_->isPortable());
    }
    else
    {
        LOG(INFO) << "Host key is present. Request for an existing ID";
        host_id_request->set_type(proto::router::HostIdRequest::EXISTING_ID);
        host_id_request->set_key(host_key.toStdString());
    }

    // Send host ID request.
    LOG(INFO) << "Send ID request to router";
    tcp_channel_->send(0, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void RouterManager::sendTelemetry()
{
    if (config_->isPortable() || !tcp_channel_ || !tcp_channel_->isAuthenticated() || host_id_ == kInvalidHostId)
        return;

    HostStorage storage;

    service_start_count_ = storage.serviceStartCount();
    successful_login_count_ = storage.successfulLoginCount();
    failed_login_count_ = storage.failedLoginCount();
    router_connect_count_ = storage.routerConnectCount();
    count_check_time_ = Clock::now() + kCountCheckInterval;

    QJsonObject general;
    general.insert("start_time", storage.serviceStartTime());
    general.insert("start_count", service_start_count_);

    QJsonObject connects;
    connects.insert("last_connect_time", storage.lastClientConnectTime());
    connects.insert("logins", successful_login_count_);
    connects.insert("logins_since_start", storage.successfulLoginCountSinceStart());
    connects.insert("failed_logins", failed_login_count_);
    connects.insert("failed_logins_since_start", storage.failedLoginCountSinceStart());

    QJsonObject router;
    router.insert("connects", router_connect_count_);
    router.insert("connects_since_start", storage.routerConnectCountSinceStart());

    QJsonObject update;
#if !defined(Q_OS_ANDROID)
    // The mobile host does not update itself.
    SystemSettings settings;

    update.insert("channel", settings.updateChannel());
    update.insert("address", settings.updateServer());
    update.insert("auto_update", settings.isAutoUpdateEnabled());
    update.insert("check_frequency", settings.updateCheckFrequency());
    update.insert("last_check_time", storage.lastUpdateCheck());

    const QString check_result = storage.updateCheckResult();
    if (!check_result.isEmpty())
        update.insert("last_check_result", check_result);
#endif

    const QVector<User> user_list = config_->userList();

    int enabled_users = 0;
    for (const User& user : user_list)
    {
        if (user.flags & User::ENABLED)
            ++enabled_users;
    }

    QJsonObject users;
    users.insert("total", user_list.size());
    users.insert("enabled", enabled_users);

    // Nothing is sent when the database is not readable.
    const Database::PasswordProtection protection = config_->passwordProtectionState();

    QJsonObject security;
    if (protection != Database::PasswordProtection::UNAVAILABLE)
        security.insert("settings_password", protection == Database::PasswordProtection::ENABLED);

    QJsonObject telemetry;
    telemetry.insert("version", proto::router::kTelemetryVersion);
    telemetry.insert("general", general);
    telemetry.insert("connects", connects);
    telemetry.insert("router", router);
    telemetry.insert("users", users);

    if (!update.isEmpty())
        telemetry.insert("update", update);

    if (!security.isEmpty())
        telemetry.insert("security", security);

    proto::router::HostToRouter message;
    message.mutable_host_telemetry()->set_json(
        QJsonDocument(telemetry).toJson(QJsonDocument::Compact).toStdString());

    LOG(INFO) << "Send telemetry to router";
    tcp_channel_->send(0, serialize(message));

    telemetry_outdated_ = false;
    next_telemetry_time_ = Clock::now() + kTelemetryInterval;
}

//--------------------------------------------------------------------------------------------------
void RouterManager::readConnectionOffer(const proto::router::ConnectionOffer& offer)
{
    LOG(INFO) << "New connection offer";

    if (offer.error_code() != proto::router::kErrorOk)
    {
        LOG(ERROR) << "Invalid connection offer";
        return;
    }

    // Every brokered connection runs the password handshake: the host authenticates the user
    // itself by name and password over SRP.
    ScopedQPointer<ServerAuthenticator> authenticator(new ServerAuthenticator());
    authenticator->setUserList(user_list_);

    if (!mlkem_seed_.isEmpty() && !authenticator->setMlkemSeed(mlkem_seed_))
        LOG(ERROR) << "Unable to set the ML-KEM seed, the connection goes without it";

    if (!config_->isPortable())
    {
        connect(authenticator.get(), &Authenticator::sig_finished,
                this, [this](Authenticator::ErrorCode error_code)
        {
            if (error_code != Authenticator::ErrorCode::SUCCESS)
                return;

            HostStorage().registerSuccessfulLogin();
            onTelemetryChanged();
        });
    }

    peer_manager_->addConnectionOffer(offer, proxy_, authenticator.release());
}

//--------------------------------------------------------------------------------------------------
void RouterManager::readUpdateCommand(const std::string& params)
{
    const QJsonObject object = QJsonDocument::fromJson(QByteArray::fromStdString(params)).object();

    const QVersionNumber version = QVersionNumber::fromString(object.value("version").toString());
    const quint32 port = static_cast<quint32>(object.value("port").toInt());
    const QByteArray public_key = QByteArray::fromBase64(object.value("key").toString().toLatin1());
    const QString update_guid = object.value("guid").toString();

    if (version.isNull() || !NetUtils::isValidPort(port) || public_key.isEmpty())
    {
        LOG(ERROR) << "Invalid update command:" << params;
        return;
    }

    LOG(INFO) << "Update command received for version" << version;
    emit sig_updateFromRouter(router_address_.host(), static_cast<quint16>(port), public_key, version, update_guid);
}

//--------------------------------------------------------------------------------------------------
void RouterManager::renewOneTimePassword()
{
    PasswordGenerator generator;
    generator.setCharacters(config_->oneTimePasswordCharacters());
    generator.setLength(config_->oneTimePasswordLength());

    one_time_password_ = generator.result();

    MilliSeconds expire_interval = config_->oneTimePasswordExpire();
    if (expire_interval > MilliSeconds(0))
        password_expire_time_ = Clock::now() + expire_interval;
    else
        password_expire_time_ = TimePoint::max();

    user_list_->setOneTimeUser(createOneTimeUser());
}

//--------------------------------------------------------------------------------------------------
User RouterManager::createOneTimeUser() const
{
    if (host_id_ == kInvalidHostId)
    {
        LOG(INFO) << "Invalid host ID";
        return User();
    }

    if (one_time_password_.isEmpty())
    {
        LOG(INFO) << "No password for one-time user";
        return User();
    }

    QString username = '#' + hostIdToString(host_id_);
    User user = User::create(username, one_time_password_);

    user.sessions = one_time_sessions_;
    user.flags = User::ENABLED;

    LOG(INFO) << "One time user" << username << "created (host_id:" << host_id_
              << "sessions:" << one_time_sessions_ << ")";
    return user;
}
