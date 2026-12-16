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

#ifndef RELAY_SESSION_H
#define RELAY_SESSION_H

#include <QObject>
#include <QByteArray>

#include <asio/ip/tcp.hpp>

#include <string>

#include "base/logging.h"
#include "base/shared_pointer.h"
#include "base/time_types.h"
#include "base/peer/host_id.h"

class Location;

class Session final : public QObject
{
    Q_OBJECT

public:
    Session(std::pair<asio::ip::tcp::socket, asio::ip::tcp::socket>&& sockets,
            const QByteArray& secret, QObject* parent = nullptr);
    ~Session();

    void start();

    qint64 sessionId() const { return session_id_; }
    const std::string& clientAddress() const { return client_address_; }
    const std::string& clientUserName() const { return client_user_name_; }
    const std::string& hostAddress() const { return host_address_; }
    HostId hostId() const { return host_id_; }
    Seconds idleTime(TimePoint current_time) const;
    Seconds duration(TimePoint current_time) const;
    qint64 bytesTransferred() const { return bytes_transferred_; }

signals:
    void sig_finished();

private:
    static void doReadSome(Session* session, int source);
    void onErrorOccurred(const Location& location, int side, const std::error_code& error_code);

    qint64 session_id_ = 0;
    std::string client_address_;
    std::string client_user_name_;
    std::string host_address_;
    HostId host_id_ = kInvalidHostId;

    TimePoint start_time_;
    TimePoint start_idle_time_;
    qint64 bytes_transferred_ = 0;

    static const int kNumberOfSides = 2;
    static const int kBufferSize = 8192;

    struct IoState
    {
        explicit IoState(std::pair<asio::ip::tcp::socket, asio::ip::tcp::socket>&& sockets)
            : socket{ std::move(sockets.first), std::move(sockets.second) }
        {
            // Nothing
        }

        bool alive = true;
        asio::ip::tcp::socket socket[kNumberOfSides];
        std::array<quint8, kBufferSize> buffer[kNumberOfSides];
    };

    SharedPointer<IoState> io_;

    std::string peer_address_[kNumberOfSides];

    LOG_DECLARE_CONTEXT(Session);
    Q_DISABLE_COPY_MOVE(Session)
};

#endif // RELAY_SESSION_H
