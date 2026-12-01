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

#include "router/workers/stun_worker.h"

#include <asio/ip/address.hpp>

#include "base/logging.h"
#include "base/serialization.h"
#include "base/net/net_utils.h"
#include "base/threading/asio_event_dispatcher.h"
#include "proto/stun.h"
#include "router/settings.h"

namespace {

const Seconds kReportInterval{ 60 };
constexpr quint64 kMaxRepliesPerWindow = 6000;

} // namespace

//--------------------------------------------------------------------------------------------------
StunWorker::StunWorker()
    : Worker(Thread::AsioDispatcher, kReportInterval)
{
    LOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
StunWorker::~StunWorker()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void StunWorker::onPrepare()
{
    const Settings& settings = Settings::instance();
    if (!settings.isStunEnabled())
    {
        LOG(INFO) << "STUN server is disabled";
        return;
    }

    QString listen_interface = settings.stunListenInterface();
    if (!NetUtils::isValidListenInterface(listen_interface))
    {
        LOG(ERROR) << "Invalid listen interface address";
        return;
    }

    quint16 port = settings.stunPort();
    if (!port)
    {
        LOG(ERROR) << "Invalid stun port specified in configuration file";
        return;
    }

    if (!openSocket(port, listen_interface))
        LOG(ERROR) << "Unable to open STUN socket";
}

//--------------------------------------------------------------------------------------------------
void StunWorker::onStart()
{
    if (udp_socket_)
        doReceiveRequest();
}

//--------------------------------------------------------------------------------------------------
void StunWorker::onStop()
{
    if (!udp_socket_)
        return;

    // Mark guard before releasing resources so that any pending ASIO handlers
    // (already completed but not yet dispatched) will see the socket is gone.
    io_->alive = false;

    std::error_code ignored_error;
    udp_socket_->cancel(ignored_error);
    udp_socket_->close(ignored_error);
    udp_socket_.reset();
}

//--------------------------------------------------------------------------------------------------
void StunWorker::onTimer(TimePoint /* now */)
{
    if (invalid_datagram_count_)
    {
        LOG(ERROR) << invalid_datagram_count_ << "invalid STUN datagram(s) dropped in the last"
                   << kReportInterval.count() << "seconds";
        invalid_datagram_count_ = 0;
    }

    if (read_error_count_)
    {
        LOG(ERROR) << read_error_count_ << "STUN socket read error(s) in the last"
                   << kReportInterval.count() << "seconds. Last error:" << last_read_error_;
        read_error_count_ = 0;
    }

    if (throttled_reply_count_)
    {
        LOG(WARNING) << throttled_reply_count_ << "STUN replies dropped in the last"
                     << kReportInterval.count() << "seconds (reply limit reached)";
        throttled_reply_count_ = 0;
    }

    reply_count_ = 0;
}

//--------------------------------------------------------------------------------------------------
bool StunWorker::openSocket(quint16 port, const QString& iface)
{
    LOG(INFO) << "Listen interface:" << (iface.isEmpty() ? "ANY" : iface) << ":" << port;

    std::error_code error_code;
    asio::ip::address listen_address;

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
        // The peers of the STUN service speak IPv4 only (see StunPeer), so the wildcard here is
        // the IPv4 one and not the dual-stack IPv6 wildcard the TCP listeners fall back to.
        listen_address = asio::ip::address_v4::any();
    }

    asio::ip::udp::endpoint endpoint(listen_address, port);

    io_ = SharedPointer<IoState>(new IoState());
    udp_socket_ = std::make_unique<asio::ip::udp::socket>(AsioEventDispatcher::ioContext());

    udp_socket_->open(endpoint.protocol(), error_code);
    if (error_code)
    {
        LOG(ERROR) << "Unable to open socket:" << error_code;
        udp_socket_.reset();
        return false;
    }

    udp_socket_->bind(endpoint, error_code);
    if (error_code)
    {
        LOG(ERROR) << "Unable to bind socket:" << error_code;

        std::error_code ignored_error;
        udp_socket_->close(ignored_error);
        udp_socket_.reset();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void StunWorker::doReceiveRequest()
{
    auto io = io_;
    udp_socket_->async_receive_from(
        asio::buffer(io_->read_buffer.data(), io_->read_buffer.size()), io_->remote_endpoint,
        [this, io](const std::error_code& error_code, size_t bytes_transferred)
    {
        if (!io->alive)
            return;

        if (error_code)
        {
            if (error_code == asio::error::operation_aborted)
                return;

            // A read error is peer-triggerable too (an ICMP port unreachable for a reply sent to a
            // spoofed source surfaces here), so it is counted rather than logged per datagram.
            ++read_error_count_;
            last_read_error_ = error_code;

            doReceiveRequest();
            return;
        }

        proto::stun::PeerToStun message;
        if (!message.ParseFromArray(io_->read_buffer.data(), static_cast<int>(bytes_transferred)))
        {
            ++invalid_datagram_count_;
        }
        else if (!message.has_endpoint_request())
        {
            ++invalid_datagram_count_;
        }
        else
        {
            const proto::stun::EndpointRequest& request = message.endpoint_request();

            if (request.magic_number() != 0xA0B1C2D3)
            {
                ++invalid_datagram_count_;
            }
            else if (reply_count_ >= kMaxRepliesPerWindow)
            {
                ++throttled_reply_count_;
            }
            else
            {
                ++reply_count_;
                doSendAddressReply(request.transaction_id(), io_->remote_endpoint);
            }
        }

        doReceiveRequest();
    });
}

//--------------------------------------------------------------------------------------------------
bool StunWorker::doSendAddressReply(quint32 transaction_id, const asio::ip::udp::endpoint& remote_endpoint)
{
    if (!udp_socket_ || !udp_socket_->is_open())
    {
        LOG(ERROR) << "UDP socket is not open";
        return false;
    }

    proto::stun::StunToPeer message;
    proto::stun::Endpoint* endpoint = message.mutable_endpoint();

    endpoint->set_transaction_id(transaction_id);
    endpoint->set_ip_address(remote_endpoint.address().to_string());
    endpoint->set_port(remote_endpoint.port());

    QByteArray reply = serialize(message);
    if (reply.isEmpty())
    {
        LOG(ERROR) << "Unable to serialize message";
        return false;
    }

    udp_socket_->async_send_to(asio::buffer(reply.constData(), reply.size()), remote_endpoint,
        [reply](const std::error_code& error_code, size_t /* bytes_transferred */)
    {
        if (error_code)
        {
            if (error_code == asio::error::operation_aborted)
                return;
            LOG(ERROR) << "Error writing to socket:" << error_code;
        }
    });

    return true;
}
