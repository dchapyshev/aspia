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

#include "base/net/tcp_server.h"

#include <QTimer>

#include <asio/ip/address.hpp>
#include <asio/ip/v6_only.hpp>

#include "base/logging.h"
#include "base/scoped_qpointer.h"
#include "base/net/flood_guard.h"
#include "base/net/net_utils.h"
#include "base/net/tcp_channel_native.h"
#include "base/peer/server_authenticator.h"
#include "base/threading/asio_event_dispatcher.h"
#include "base/threading/worker.h"

namespace {

const Seconds kHandshakeTimeout{ 10 };

} // namespace

//--------------------------------------------------------------------------------------------------
TcpServer::TcpServer(QObject* parent)
    : QObject(parent),
      acceptor_(AsioEventDispatcher::ioContext()),
      minimum_handshake_version_(Authenticator::kCurrentHandshakeVersion),
      flood_guard_(std::make_unique<FloodGuard>())
{
    // FloodGuard defaults (60/min per address, pending cap 32) suit a single-host listener.
    // Roles serving many peers (router) call setRateLimit / setMaxPendingConnections directly.
    connect(Worker::current(), &Worker::sig_tick, this, &TcpServer::onTimer);
}

//--------------------------------------------------------------------------------------------------
TcpServer::~TcpServer()
{
    // Mark guard before releasing resources so that any pending ASIO handlers
    // (already completed but not yet dispatched) will see the object is gone.
    *alive_guard_ = false;

    std::error_code ignored_error;
    acceptor_.cancel(ignored_error);
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setUserList(SharedPointer<UserList> user_list)
{
    user_list_ = user_list;
    DCHECK(user_list_);
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setPrivateKey(const SecureByteArray& private_key)
{
    private_key_ = private_key;
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setMlkemSeed(const SecureByteArray& seed)
{
    mlkem_seed_ = seed;
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setAnonymousAccess(
    ServerAuthenticator::AnonymousAccess anonymous_access, quint32 session_types)
{
    anonymous_access_ = anonymous_access;
    anonymous_session_types_ = session_types;
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setMinimumHandshakeVersion(proto::key_exchange::HandshakeVersion version)
{
    minimum_handshake_version_ = version;
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setMaxPendingConnections(int max_pending)
{
    if (max_pending <= 0)
    {
        LOG(ERROR) << "Invalid max pending connections:" << max_pending;
        return;
    }

    flood_guard_->setMaxPending(max_pending);
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setMaxConnectionsPerMinute(int max_per_minute)
{
    if (max_per_minute <= 0)
    {
        LOG(ERROR) << "Invalid max connections per minute:" << max_per_minute;
        return;
    }

    flood_guard_->setRateLimit(Seconds{60}, max_per_minute);
}

//--------------------------------------------------------------------------------------------------
void TcpServer::setWhiteList(const QStringList& white_list)
{
    white_list_ = white_list;
}

//--------------------------------------------------------------------------------------------------
bool TcpServer::start(quint16 port, const QString& iface)
{
    if (acceptor_.is_open())
    {
        LOG(ERROR) << "Tcp server is already started";
        return false;
    }

    LOG(INFO) << "Listen interface:" << (iface.isEmpty() ? "ANY" : iface) << ":" << port;

    asio::ip::address listen_address;
    asio::error_code error_code;

    if (!iface.isEmpty())
    {
        listen_address = asio::ip::make_address(iface.toLocal8Bit().toStdString(), error_code);
        if (error_code)
        {
            LOG(ERROR) << "Invalid listen address:" << iface << "(" << error_code << ")";
            return false;
        }
    }
    else
    {
        listen_address = asio::ip::address_v6::any();
    }

    asio::ip::tcp::endpoint endpoint(listen_address, port);

    acceptor_.open(endpoint.protocol(), error_code);
    if (error_code == asio::error::address_family_not_supported && iface.isEmpty())
    {
        // IPv6 is turned off in the kernel (ipv6.disable=1 on Linux).
        LOG(INFO) << "IPv6 is not supported, listening on IPv4 only";
        endpoint.address(asio::ip::address_v4::any());
        acceptor_.open(endpoint.protocol(), error_code);
    }

    if (error_code)
    {
        LOG(ERROR) << "acceptor::open failed:" << error_code;
        return false;
    }

    // Asio clears IPV6_V6ONLY by itself on Windows only. On Linux the default comes from
    // net.ipv6.bindv6only, and with 1 there the IPv6 wildcard would not accept IPv4 peers.
    if (endpoint.protocol() == asio::ip::tcp::v6())
    {
        acceptor_.set_option(asio::ip::v6_only(false), error_code);
        if (error_code)
            LOG(WARNING) << "Unable to enable dual-stack mode:" << error_code;
    }

    // SO_REUSEADDR means different things on the two platforms, hence the split. On Unix it lets a
    // restarted service bind its port again while connections of the previous instance are still in
    // TIME_WAIT, and a second listener still cannot take a port that somebody already listens on.
    // On Windows any process under any account can bind the same port and the connections go to
    // whoever bound last, so there the port is claimed exclusively. A restart does not suffer from
    // that, because on Windows TIME_WAIT holds connections and not listening sockets.
#if defined(Q_OS_WINDOWS)
    acceptor_.set_option(
        asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>(true), error_code);
#else
    acceptor_.set_option(asio::ip::tcp::acceptor::reuse_address(true), error_code);
#endif
    if (error_code)
    {
        LOG(ERROR) << "acceptor::set_option failed:" << error_code;
        std::error_code ignored_error;
        acceptor_.close(ignored_error);
        return false;
    }

    acceptor_.bind(endpoint, error_code);
    if (error_code)
    {
        LOG(ERROR) << "acceptor::bind failed:" << error_code;
        std::error_code ignored_error;
        acceptor_.close(ignored_error);
        return false;
    }

    acceptor_.listen(asio::ip::tcp::socket::max_listen_connections, error_code);
    if (error_code)
    {
        LOG(ERROR) << "acceptor::listen failed:" << error_code;
        std::error_code ignored_error;
        acceptor_.close(ignored_error);
        return false;
    }

    doAccept();
    return true;
}

//--------------------------------------------------------------------------------------------------
bool TcpServer::hasReadyConnections()
{
    return !ready_.isEmpty();
}

//--------------------------------------------------------------------------------------------------
TcpChannel* TcpServer::nextReadyConnection()
{
    if (ready_.isEmpty())
        return nullptr;

    TcpChannel* channel = ready_.front();
    channel->setParent(nullptr);

    ready_.pop_front();
    return channel;
}

//--------------------------------------------------------------------------------------------------
void TcpServer::onTimer(TimePoint now)
{
    QList<TcpChannel*> expired;

    for (const PendingConnection& connection : std::as_const(pending_))
    {
        if (now - connection.accept_time >= kHandshakeTimeout)
            expired.append(connection.channel);
    }

    if (expired.isEmpty())
        return;

    LOG(WARNING) << "Dropped stale pending connections:" << expired.size();

    for (TcpChannel* channel : std::as_const(expired))
    {
        removePendingChannel(channel);
        channel->deleteLater();
    }
}

//--------------------------------------------------------------------------------------------------
void TcpServer::doAccept()
{
    auto guard = alive_guard_;
    acceptor_.async_accept([this, guard](const std::error_code& error_code, asio::ip::tcp::socket socket)
    {
        if (!*guard)
            return;

        if (error_code)
        {
            if (error_code == asio::error::operation_aborted)
                return;

            LOG(ERROR) << "Error while accepting connection:" << error_code;

            QTimer::singleShot(Seconds(1), this, [this, guard]()
            {
                if (*guard)
                    doAccept();
            });
            return;
        }
        else
        {
            if (!flood_guard_->check(socket, pending_.size()))
            {
                LOG(TRACE) << "Connection rejected by flood guard";
                // socket goes out of scope here - asio's destructor closes the descriptor.
                doAccept();
                return;
            }

            // The white list is enforced here, before the handshake, so unwanted peers are dropped
            // without consuming a pending slot or any cryptographic work.
            if (!white_list_.isEmpty())
            {
                std::error_code endpoint_error;
                const asio::ip::tcp::endpoint endpoint = socket.remote_endpoint(endpoint_error);
                const QString address = endpoint_error ?
                    QString() : QString::fromStdString(endpoint.address().to_string());

                if (!NetUtils::isAddressInWhiteList(white_list_, address))
                {
                    LOG(TRACE) << "Connection rejected by white list:" << address;
                    doAccept();
                    return;
                }
            }

            ScopedQPointer<ServerAuthenticator> authenticator(new ServerAuthenticator());
            authenticator->setUserList(user_list_);
            authenticator->setMinimumHandshakeVersion(minimum_handshake_version_);

            if (!private_key_.isEmpty() && !authenticator->setPrivateKey(private_key_))
            {
                LOG(ERROR) << "Failed to set private key for authenticator";
                doAccept();
                return;
            }

            if (!mlkem_seed_.isEmpty() && !authenticator->setMlkemSeed(mlkem_seed_))
            {
                LOG(ERROR) << "Failed to set ML-KEM seed for authenticator";
                doAccept();
                return;
            }

            if (!private_key_.isEmpty() || !mlkem_seed_.isEmpty())
            {
                if (!authenticator->setAnonymousAccess(anonymous_access_, anonymous_session_types_))
                {
                    LOG(ERROR) << "Failed to set anonymous access settings";
                    doAccept();
                    return;
                }
            }

            QPointer<ServerAuthenticator> weak_authenticator = authenticator.get();
            QPointer<TcpChannel> channel = new TcpChannelNative(
                TcpChannel::Type::DIRECT, std::move(socket), authenticator.release(), this);

            connect(channel, &TcpChannel::sig_authenticated, this, [this, channel, weak_authenticator]()
            {
                if (!channel)
                    return;

                removePendingChannel(channel);

                // Probe connections (e.g. OnlineCheckerDirect) only need a successful auth to
                // confirm the host is reachable and the credentials are valid. Skip the ready
                // queue and the confirmation flow - just close the channel cleanly.
                //
                // The channel emits sig_authenticated before calling authenticator_.reset(), so
                // the authenticator is guaranteed alive while this slot runs. The captured
                // QPointer is still used as a defensive guard in case that ordering ever changes.
                if (weak_authenticator && weak_authenticator->isProbe())
                {
                    channel->deleteLater();
                    return;
                }

                ready_.append(channel);
                emit sig_newConnection();
            });

            connect(channel, &TcpChannel::sig_errorOccurred,
                    this, [this, channel](TcpChannel::ErrorCode error_code)
            {
                if (!channel)
                    return;

                removePendingChannel(channel);
                emit sig_errorOccurred(QString::fromStdString(channel->peerAddress()),
                                       QString::fromStdString(channel->peerUserName()));
                channel->deleteLater();
            });

            // Connection accepted.
            pending_.emplace_back(PendingConnection{ channel, Clock::now() });

            // Start authentication.
            channel->doAuthentication();
        }

        // Accept next connection.
        doAccept();
    });
}

//--------------------------------------------------------------------------------------------------
void TcpServer::removePendingChannel(TcpChannel* channel)
{
    // Disconnect all connected signals between the server and channel.
    disconnect(channel, nullptr, this, nullptr);

    // Remove channel from pending queue.
    for (auto it = pending_.begin(); it != pending_.end(); ++it)
    {
        if (it->channel != channel)
            continue;

        pending_.erase(it);
        break;
    }
}
