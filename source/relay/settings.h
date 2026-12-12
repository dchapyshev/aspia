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

#ifndef RELAY_SETTINGS_H
#define RELAY_SETTINGS_H

#include <QByteArray>
#include <QString>

#include "base/ini_file.h"
#include "base/time_types.h"

class Settings
{
public:
    Settings();
    ~Settings();

    // The configuration of the running relay, shared by every thread.
    static void load();
    static const Settings& instance();

    QString filePath();

    bool isEmpty() const;
    bool hasError() const;

    void reset();
    bool sync();

    void setRouterAddress(const QString& address);
    QString routerAddress() const;

    void setRouterPort(quint16 port);
    quint16 routerPort() const;

    QString routerPublicKeyFile() const;
    QByteArray routerPublicKey() const;

    void setListenInterface(const QString& iface);
    QString listenInterface() const;

    void setPeerAddress(const QString& address);
    QString peerAddress() const;

    void setPeerPort(quint16 port);
    quint16 peerPort() const;

    void setPeerIdleTimeout(Minutes timeout);
    Minutes peerIdleTimeout() const;

    void setMaxPeerCount(quint32 count);
    quint32 maxPeerCount() const;

    void setUpdateAddress(const QString& address);
    QString updateAddress() const;

    void setUpdateChannel(const QString& channel);
    QString updateChannel() const;

private:
    IniFile ini_;
};

#endif // RELAY_SETTINGS_H
