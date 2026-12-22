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

#ifndef CLIENT_DESKTOP_MANAGEMENT_TAB_H
#define CLIENT_DESKTOP_MANAGEMENT_TAB_H

#include <QHash>
#include <QPointer>

#include <memory>

#include "client/config.h"
#include "client/desktop/tab.h"
#include "client/desktop/management/sidebar.h"
#include "client/router/router_rpc.h"

namespace Ui {
class ManagementTab;
} // namespace Ui

namespace proto::peer {
enum SessionType : int;
} // namespace proto::peer

namespace proto::router {
class HostResult;
} // namespace proto::router

class ContentWidget;
class LocalGroupWidget;
class QDialog;
class QMenu;
class RouterAccessLogWidget;
class RouterClientsWidget;
class RouterGroupWidget;
class RouterHostsWidget;
class RouterRelaysWidget;
class RouterSession;
class RouterStatusWidget;
class RouterTempHostsWidget;
class RouterUpdatesWidget;
class RouterUsersWidget;
class SearchWidget;

class ManagementTab final : public Tab
{
    Q_OBJECT

public:
    explicit ManagementTab(QWidget* parent = nullptr);
    ~ManagementTab() final;

    // Tab implementation.
    QVariantMap saveState() final;
    void restoreState(const QVariantMap& state) final;
    void activate() final;
    void deactivate() final;
    QString searchText() const final;
    void searchTextChanged(const QString& text) final;

    void reloadRouter();
    void connectLocalHost(qint64 entry_id, proto::peer::SessionType session_type);
    void connectRouterHost(const HostConfig& host, proto::peer::SessionType session_type);

private slots:
    void onSwitchContent(SidebarItem::Type type);
    void onSidebarContextMenu(SidebarItem::Type type, const QPoint& pos);
    void onCurrentHostChanged(qint64 entry_id);
    void onConnectAction(QAction* action);
    void onLocalConnect(qint64 entry_id);
    void onRouterGroupConnect();
    void onRouterHostConnect();
    void onTempHostConnect();
    void onSearchConnect();
    void onLocalHostContextMenu(qint64 entry_id, const QPoint& pos);
    void onSearchContextMenu(const QPoint& pos);
    void onAddHost();
    void onEditHost();
    void onCopyHost();
    void onRemoveHost();
    void onUserContextMenu(const QPoint& pos);
    void onHostContextMenu(const QPoint& pos, int column);
    void onTempHostContextMenu(const QPoint& pos);
    void onClientContextMenu(const QPoint& pos, int column);
    void onRelayContextMenu(const QPoint& pos, int column);
    void onAccessLogContextMenu(const QPoint& pos, int column);
    void onVersionContextMenu(const QPoint& pos);
    void onRouterGroupContextMenu(const QPoint& pos);
    void onAddUserAction();
    void onEditUserAction();
    void onDeleteUserAction();
    void onAddWorkspaceAction();
    void onEditWorkspaceAction();
    void onDeleteWorkspaceAction();
    void onAddGroupAction();
    void onEditGroupAction();
    void onDeleteGroupAction();
    void onChangeRouterPassword();
    void onClearRouterEvents();
    void onExportBookAction();
    void onImportBookAction();
    void onReloadAction();
    void onSaveAction();
    void onDisconnectAction();
    void onRemoveHostAction();
    void onApproveHostAction();
    void onCheckHostUpdatesAction();
    void onHostUpdateChannelAction(QAction* action);
    void onHostTelemetryAction();
    void onChangeUpdateApprovalAction();
    void onCheckUpdatesAction();
    void onAccessLogEntryAction();
    void onOnlineCheckToggled(bool checked);
    void onTwoFactorRequired();
    void onRouterKeyChanged(const QString& address);

private:
    void showNextTwoFactorPrompt();
    void switchContent(ContentWidget* new_widget);
    void updateActionsState();
    void addUpdateChannelMenu(QMenu* menu);
    RouterTempHostsWidget* currentTempHostsWidget() const;
    QList<RouterHost> selectedRouterHosts() const;
    QList<RouterHost> selectedOnlineRouterHosts() const;
    proto::peer::SessionType defaultSessionType() const;

    bool readLocalHost(qint64 entry_id, LocalHostConfig* host);
    bool validateHostForConnect(const HostConfig& host);
    void setHostConnectTime(qint64 entry_id);
    qint64 currentHostEntryId() const;
    void refreshItem(qint64 entry_id);
    void removeItem(qint64 entry_id);

    using HostRequest = std::function<void(RouterSession*, HostId, RouterCallback<proto::router::HostResult>)>;
    void sendHostRequests(const QList<RouterHost>& hosts, const HostRequest& request,
                          const std::function<QString(int)>& error_text);

    std::unique_ptr<Ui::ManagementTab> ui;

    QPointer<QDialog> two_factor_dialog_;
    bool two_factor_dismissed_ = false;
    ContentWidget* current_content_ = nullptr;
    ContentWidget* previous_content_ = nullptr;

    LocalGroupWidget* local_group_widget_ = nullptr;
    RouterGroupWidget* router_group_widget_ = nullptr;
    RouterHostsWidget* router_hosts_widget_ = nullptr;
    RouterTempHostsWidget* router_temp_hosts_widget_ = nullptr;
    RouterTempHostsWidget* router_qs_hosts_widget_ = nullptr;
    RouterUsersWidget* router_users_widget_ = nullptr;
    RouterClientsWidget* router_clients_widget_ = nullptr;
    RouterRelaysWidget* router_relays_widget_ = nullptr;
    RouterAccessLogWidget* router_access_log_widget_ = nullptr;
    RouterUpdatesWidget* router_updates_widget_ = nullptr;
    RouterStatusWidget* router_status_widget_ = nullptr;
    SearchWidget* search_widget_ = nullptr;

    Q_DISABLE_COPY_MOVE(ManagementTab)
};

#endif // CLIENT_DESKTOP_MANAGEMENT_TAB_H
