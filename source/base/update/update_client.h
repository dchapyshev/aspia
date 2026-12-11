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

#ifndef BASE_UPDATE_UPDATE_CLIENT_H
#define BASE_UPDATE_UPDATE_CLIENT_H

#include <QFile>

#include "base/net/proxy_settings.h"
#include "base/net/tcp_channel.h"
#include "base/update/update_info.h"

namespace proto::router {
class UpdateFilePart;
class UpdateManifest;
} // namespace proto::router

// Takes an update from the update server of the router: the signed manifest of one version and the
// installer of this application from it.
class UpdateClient final : public QObject
{
    Q_OBJECT

public:
    explicit UpdateClient(const QString& package, QObject* parent = nullptr);
    ~UpdateClient() final;

    // Replaces the keys the manifest is checked against. By default they are the keys the
    // application carries.
    void setPublicKeys(const QList<QByteArray>& public_keys);

    // The server is reached through the proxy of |proxy| if it is enabled.
    void setProxy(const ProxySettings& proxy);

    // Connects to the update server at |address| and |port| with its |public_key| and asks for the
    // manifest of |version|. The manifest has to be signed and of a version newer than this
    // application. |update_guid| is the guid the router gave the update, the server is told it.
    void start(const QString& address, quint16 port, const QByteArray& public_key,
               const QVersionNumber& version, const QString& update_guid);

    // Downloads the installer the manifest names into |file_path|. Called after sig_checkFinished.
    void download(const QString& file_path);

signals:
    void sig_checkFinished(const UpdateInfo& update_info);
    void sig_checkFailed();
    void sig_downloadCompleted();
    void sig_downloadFailed();

private slots:
    void onTcpReady();
    void onTcpErrorOccurred(TcpChannel::ErrorCode error_code);
    void onTcpMessageReceived(quint8 channel_id, const QByteArray& buffer);
    void onTimer(TimePoint now);

private:
    void readManifest(const proto::router::UpdateManifest& manifest);
    void readFilePart(const proto::router::UpdateFilePart& part);
    void requestFilePart();
    void fail();
    void finish();

    enum class State { IDLE, CHECKING, CHECKED, DOWNLOADING, FINISHED };

    QList<QByteArray> public_keys_;
    ProxySettings proxy_;

    const QString package_;
    QString os_;
    QString arch_;
    QString format_;
    QVersionNumber version_;
    QString update_guid_;

    ScopedQPointer<TcpChannel> tcp_channel_;
    State state_ = State::IDLE;
    qint64 request_id_ = 0;
    TimePoint reply_deadline_ = TimePoint::max();

    QFile file_;
    qint64 file_size_ = 0;

    Q_DISABLE_COPY_MOVE(UpdateClient)
};

#endif // BASE_UPDATE_UPDATE_CLIENT_H
