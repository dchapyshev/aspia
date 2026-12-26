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

#ifndef CLIENT_DESKTOP_MAIN_WINDOW_H
#define CLIENT_DESKTOP_MAIN_WINDOW_H

#include <QByteArray>
#include <QMainWindow>
#include <QPointer>

#include <memory>

#include "client/desktop/tab.h"
#include "client/mcp/mcp_controller.h"

namespace Ui {
class MainWindow;
} // namespace Ui

namespace proto::peer {
enum SessionType : int;
} // namespace proto::peer

class AppLock;
class ClientWindow;
class Tab;
class ManagementTab;
class SearchDialog;
class QLineEdit;
class HostConfig;

class MainWindow final
    : public QMainWindow,
      public McpController::MainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() final;

    bool hasSessions() const;

public slots:
    void showAndActivate();

signals:
    // The state of the window is saved by then, and the window is expected to be destroyed.
    void sig_lockRequested();
    void sig_changeDatabaseRequested();

protected:
    // QMainWindow implementation.
    void closeEvent(QCloseEvent* event) final;

    // McpController::MainWindow implementation.
    QList<McpController::ClientInfo> mcpClients() const final;
    McpController::DesktopWindow* mcpDesktopWindow(qint64 client_id) const final;
    McpController::FileTransferWindow* mcpFileTransferWindow(qint64 client_id) const final;
    McpController::TerminalWindow* mcpTerminalWindow(qint64 client_id) const final;
    McpController::SystemInfoWindow* mcpSystemInfoWindow(qint64 client_id) const final;
    McpController::ChatWindow* mcpChatWindow(qint64 client_id) const final;
    QString mcpClientDialog(qint64 client_id) const final;
    void mcpCloseClient(qint64 client_id) final;
    bool mcpShowClient(qint64 client_id) final;
    bool mcpAsksCredentials() const final;
    void mcpConnectLocalHost(qint64 entry_id, proto::peer::SessionType session_type) final;
    void mcpConnectRouterHost(const HostConfig& host, proto::peer::SessionType session_type) final;

private slots:
    void onAfterThemeChanged();
    void onQuickConnect();
    void onCredentials();
    void onProfiles();
    void onSettings();
    void onChangeDatabase();
    void onLock();
    void onHelp();
    void onAbout();
    void onCurrentTabChanged(int index);
    void onCloseTab(int index);
    void onSearchTextChanged(const QString& text);
    void onFindAction();
    void onConnect(const HostConfig& host, proto::peer::SessionType session_type);
    void onTabDetachRequested(int index, const QPoint& global_pos);
    void onTabDragMove(const QPoint& global_pos);
    void onTabDragFinished(const QPoint& global_pos);
    void onTabFullscreenRequested(bool enabled);
    void onTabMinimizeRequested();
    void onTabShowRequested();
    void onAlwaysOnTop(bool checked);
    void onMcpConnector(bool enable);
    void onMcpClientsChanged(const QStringList& clients);
    void onLockRequested();
    void onDesktopConfigChanged();

private:
    void saveWindowState();
    void updateMcpConnector();
    void addTab(Tab* tab, const QString& title, const QIcon& icon);
    bool tabBarHitTest(const QPoint& global_pos) const;
    void hideCloseButtonForTab(int index);
    Tab* tabAt(int index);
    bool activateTab(Tab::Type type);
    bool showTab(Tab* tab);
    ManagementTab* managementTab() const;
    ClientWindow* clientWindow(qint64 client_id) const;
    void showSearchDialog();
    void syncSearchField();
    void installTabActions(Tab* tab);
    void removeTabActions();
    void updateSeparatorVisibility();
    QMenu* menuForActionGroup(Tab::ActionRole group) const;

    std::unique_ptr<Ui::MainWindow> ui;

    QLineEdit* search_field_ = nullptr;
    QAction* search_action_ = nullptr;
    SearchDialog* search_dialog_ = nullptr;
    AppLock* app_lock_ = nullptr;
    Tab* active_tab_ = nullptr;
    QList<QPointer<QAction>> tab_toolbar_actions_;
    QList<QPair<QMenu*, QList<QPointer<QAction>>>> tab_menu_actions_;

    McpController* mcp_controller_ = nullptr;
    QString window_title_;
    bool session_ending_ = false;

    Q_DISABLE_COPY_MOVE(MainWindow)
};

#endif // CLIENT_DESKTOP_MAIN_WINDOW_H
