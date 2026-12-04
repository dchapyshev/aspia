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

#include "router/workers/relay_worker.h"

#include "base/logging.h"
#include "base/scoped_qpointer.h"
#include "base/serialization.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/secure_byte_array.h"
#include "base/net/net_utils.h"
#include "base/net/tcp_channel.h"
#include "base/net/tcp_server.h"
#include "router/relay.h"
#include "router/settings.h"
#include "router/shared_key_pool.h"
#include "router/workers/client_worker.h"

namespace {

// How often the router asks its relays about their peers. The statistics are shown to the
// administrators, so the interval is a compromise between a fresh list and the traffic of the
// polling itself.
constexpr Seconds kStatisticsInterval { 5 };

} // namespace

//--------------------------------------------------------------------------------------------------
RelayWorker::RelayWorker()
    : Worker(Thread::AsioDispatcher, Seconds(1))
{
    LOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
RelayWorker::~RelayWorker()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::requestRelayList(QObject* context, RelayListCallback callback)
{
    request(context, [this]() { return doRelayList(); }, std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::stopRelay(qint64 relay_id, QObject* context, ResultCallback callback)
{
    request(context, [this, relay_id]() { return doStopRelay(relay_id); }, std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::disconnectPeerSession(qint64 relay_id, const proto::router::PeerRequest& request,
                                        QObject* context, ResultCallback callback)
{
    Worker::request(context, [this, relay_id, request]()
    {
        Relay* relay = relayById(relay_id);
        if (!relay)
            return false;

        relay->disconnectPeerSession(request);
        return true;
    },
    std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::notifyKeyUsed(qint64 session_id, quint32 key_id)
{
    post([this, session_id, key_id]()
    {
        if (Relay* relay = relayById(session_id))
            relay->sendKeyUsed(key_id);
    });
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::onClientsChanged(quint32 clients_mask)
{
    const bool had_admins = (clients_mask_ & ClientWorker::CLIENT_ADMINS) != 0;
    clients_mask_ = clients_mask;

    // An administrator that has just connected must not wait a whole interval for the first list.
    if (!had_admins)
        next_statistics_time_ = TimePoint();

    requestStatistics(Clock::now());
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::onPrepare()
{
    const Settings& settings = Settings::instance();

    SecureByteArray mlkem_seed(settings.relayMlkemSeed().value_or(SecureByteArray()));
    if (!MlkemKeyPair::fromSeed(mlkem_seed).isValid())
    {
        LOG(ERROR) << "The relay ML-KEM seed is missing or invalid in the configuration file";
        return;
    }

    QString listen_interface = settings.relayListenInterface();
    if (!NetUtils::isValidListenInterface(listen_interface))
    {
        LOG(ERROR) << "Invalid listen interface address";
        return;
    }

    quint16 port = settings.relayPort();
    if (!port)
    {
        LOG(ERROR) << "Invalid relay port specified in configuration file";
        return;
    }

    QStringList white_list = settings.relayWhiteList();
    if (white_list.isEmpty())
        LOG(INFO) << "Connections from all relays will be allowed";
    else
        LOG(INFO) << "Allowed relays:" << white_list;

    // Relays are a small, stable set of infrastructure servers - a handful at most - so a few
    // slots are plenty and tight caps make a misbehaving or spoofed relay obvious.
    static constexpr int kMaxPendingConnections = 10;
    static constexpr int kMaxConnectionsPerMinute = 30;

    // Relay listener accepts relay sessions only (anonymous access).
    server_ = new TcpServer();
    connect(server_, &TcpServer::sig_newConnection, this, &RelayWorker::onNewRelayConnection);

    server_->setMlkemSeed(mlkem_seed);
    server_->setAnonymousAccess(
        ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_RELAY);
    server_->setMaxPendingConnections(kMaxPendingConnections);
    server_->setMaxConnectionsPerMinute(kMaxConnectionsPerMinute);
    server_->setWhiteList(white_list);
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::onStart()
{
    if (!server_)
        return;

    const Settings& settings = Settings::instance();
    if (!server_->start(settings.relayPort(), settings.relayListenInterface()))
    {
        LOG(ERROR) << "Unable to start relay listener";
        server_.reset();
    }
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::onStop()
{
    server_.reset();

    for (auto* relay : std::as_const(relays_))
    {
        relay->disconnect();
        delete relay;
    }

    relays_.clear();
    SharedKeyPool::instance().clear();
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::onTimer(TimePoint now)
{
    requestStatistics(now);
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::onNewRelayConnection()
{
    static constexpr int kMaxRelays = 5;

    CHECK(server_);
    while (server_->hasReadyConnections())
    {
        ScopedQPointer<TcpChannel> channel(server_->nextReadyConnection());

        if (relays_.size() >= size_t(kMaxRelays))
        {
            LOG(ERROR) << "Too many relay sessions. Connection is rejected for" << channel->peerAddress();
            continue;
        }

        LOG(INFO) << "New relay session:" << channel->peerAddress();

        Relay* relay = new Relay(channel.release(), this);
        relays_.emplace_back(relay);

        connect(relay, &Relay::sig_finished, this, &RelayWorker::onRelayFinished);

        relay->start();
        emit sig_relaysChanged();
    }
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::onRelayFinished()
{
    Relay* relay = static_cast<Relay*>(sender());
    CHECK(relay);
    removeRelay(relay);
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::requestStatistics(TimePoint now)
{
    // The only place that decides whether the relays are asked at all: nobody looks at the
    // statistics while no administrator is connected, and the interval bounds how old the list
    // they see may be.
    if (!(clients_mask_ & ClientWorker::CLIENT_ADMINS) || now < next_statistics_time_)
        return;

    next_statistics_time_ = now + kStatisticsInterval;

    for (auto* relay : std::as_const(relays_))
        relay->sendStatisticsRequest();
}

//--------------------------------------------------------------------------------------------------
void RelayWorker::removeRelay(Relay* relay)
{
    const qint64 session_id = relay->sessionId();

    relay->stop();
    relay->deleteLater();
    std::erase(relays_, relay);

    SharedKeyPool::instance().remove(session_id);

    emit sig_relaysChanged();
}

//--------------------------------------------------------------------------------------------------
Relay* RelayWorker::relayById(qint64 session_id)
{
    for (auto* relay : std::as_const(relays_))
    {
        if (relay->sessionId() == session_id)
            return relay;
    }

    return nullptr;
}

//--------------------------------------------------------------------------------------------------
proto::router::RelayList RelayWorker::doRelayList() const
{
    proto::router::RelayList relay_list;

    for (const auto* relay : std::as_const(relays_))
    {
        proto::router::RelayInfo* item = relay_list.add_relay();

        // Generic session info.
        item->set_entry_id(relay->sessionId());
        item->set_timepoint(relay->startTime());
        item->set_ip_address(relay->address());
        item->mutable_version()->CopyFrom(serialize(relay->version()));
        item->set_os_name(relay->osName());
        item->set_computer_name(relay->computerName());
        item->set_architecture(relay->architecture());

        // Statistics info.
        const std::optional<proto::router::RelayStatistics>& statistics = relay->statistics();
        if (statistics.has_value())
        {
            item->mutable_statistics()->mutable_peer()->CopyFrom(statistics->peer());
            item->mutable_statistics()->set_uptime(statistics->uptime());
        }

        // Other info.
        item->set_pool_size(SharedKeyPool::instance().count(relay->sessionId()));
    }

    return relay_list;
}

//--------------------------------------------------------------------------------------------------
bool RelayWorker::doStopRelay(qint64 relay_id)
{
    if (relay_id == -1)
    {
        while (!relays_.empty())
            removeRelay(relays_.front());
        return true;
    }

    Relay* relay = relayById(relay_id);
    if (!relay)
        return false;

    removeRelay(relay);
    return true;
}

