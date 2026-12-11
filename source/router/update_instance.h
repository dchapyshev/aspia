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

#ifndef ROUTER_UPDATE_INSTANCE_H
#define ROUTER_UPDATE_INSTANCE_H

#include "base/net/tcp_channel.h"

class UpdateMirror;

namespace proto::router {
class UpdateFileRequest;
class UpdateManifestRequest;
} // namespace proto::router

// A connection to the update server through which an application takes its update.
class UpdateInstance final : public QObject
{
    Q_OBJECT

public:
    UpdateInstance(UpdateMirror& mirror, TcpChannel* channel, QObject* parent);
    ~UpdateInstance() final;

    void start();
    void sendManifest(const proto::router::UpdateManifestRequest& request);

    const std::string& peerAddress() const;
    const QString& updateGuid() const { return update_guid_; }

signals:
    void sig_manifestRequest(const proto::router::UpdateManifestRequest& request);
    void sig_downloadProgress(int percentage);
    void sig_finished();

private slots:
    void onTcpErrorOccurred(TcpChannel::ErrorCode error_code);
    void onTcpMessageReceived(quint8 channel_id, const QByteArray& buffer);
    void onTimer(TimePoint now);

private:
    void readFileRequest(const proto::router::UpdateFileRequest& request);

    UpdateMirror& mirror_;
    TcpChannel* tcp_channel_ = nullptr;
    TimePoint idle_deadline_ = TimePoint::max();
    TimePoint session_deadline_ = TimePoint::max();
    bool refused_ = false;
    QString update_guid_;

    Q_DISABLE_COPY_MOVE(UpdateInstance)
};

#endif // ROUTER_UPDATE_INSTANCE_H
