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

#ifndef CLIENT_DESKTOP_STANDALONE_CLIENT_H
#define CLIENT_DESKTOP_STANDALONE_CLIENT_H

#include <QPointer>
#include <QSet>
#include <QWidget>

#include "client/router/router_types.h"

namespace proto::peer {
enum SessionType : int;
} // namespace proto::peer

class ClientWindow;
class HostConfig;
class QDialog;
class RouterController;
class RouterStatusWidget;

class StandaloneClient final : public QWidget
{
    Q_OBJECT

public:
    explicit StandaloneClient(QWidget* parent = nullptr);
    ~StandaloneClient() final;

    bool start(const HostConfig& host, const QString& display_name, proto::peer::SessionType session_type);

protected:
    // QWidget implementation.
    void closeEvent(QCloseEvent* event) final;

    // QObject implementation.
    bool eventFilter(QObject* object, QEvent* event) final;

private slots:
    void onConnectRequested(const HostConfig& host, proto::peer::SessionType session_type);
    void onRouterRequired(bool required);
    void onRouterStatusChanged(RouterStatus status);
    void onTwoFactorRequired();
    void onRouterKeyChanged(const QString& address);
    void onReleaseRouter();

private:
    bool openSession(const HostConfig& host, proto::peer::SessionType session_type);
    void closeWaitingWindows();
    void fetchConnectionOffers();

    QString display_name_;
    RouterStatusWidget* status_widget_ = nullptr;
    QPointer<RouterController> router_controller_;
    QSet<ClientWindow*> waiting_windows_;
    QPointer<QDialog> two_factor_dialog_;

    Q_DISABLE_COPY_MOVE(StandaloneClient)
};

#endif // CLIENT_DESKTOP_STANDALONE_CLIENT_H
