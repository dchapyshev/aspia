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

#ifndef CLIENT_WORKERS_ROUTER_WORKER_H
#define CLIENT_WORKERS_ROUTER_WORKER_H

#include <QVersionNumber>

#include <optional>

#include "base/net/tcp_channel.h"
#include "base/threading/worker.h"

class RouterWorker final : public Worker
{
    Q_OBJECT

public:
    RouterWorker();
    ~RouterWorker() final;

public slots:
    void onConnect();
    void onDisconnect();
    void onReconnect();
    void onSendMessage(quint8 channel_id, const QByteArray& buffer);

signals:
    void sig_authenticated(const QVersionNumber& peer_version, const QByteArray& mlkem_public_key);
    void sig_errorOccurred(TcpChannel::ErrorCode error_code);
    void sig_sessionMessageReceived(quint8 channel_id, const QByteArray& buffer);
    void sig_syncMessageReceived(const QByteArray& buffer);
    void sig_reconnecting();

protected:
    // Worker implementation.
    void onStart() final;
    void onStop() final;
    void onTimer(TimePoint now) final;

private slots:
    void onChannelAuthenticated();
    void onChannelErrorOccurred(TcpChannel::ErrorCode error_code);
    void onChannelMessageReceived(quint8 channel_id, const QByteArray& buffer);

private:
    struct Connection
    {
        TcpChannel* channel = nullptr;
        int reconnect_countdown = 0;
    };

    void startConnection();

    // Present while the router should stay connected.
    std::optional<Connection> connection_;

    Q_DISABLE_COPY_MOVE(RouterWorker)
};

#endif // CLIENT_WORKERS_ROUTER_WORKER_H
