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

#ifndef CLIENT_DESKTOP_MANAGEMENT_ROUTER_GROUP_WIDGET_H
#define CLIENT_DESKTOP_MANAGEMENT_ROUTER_GROUP_WIDGET_H

#include <memory>

#include <QPoint>

#include "client/config.h"
#include "client/page_model.h"
#include "client/desktop/management/content_widget.h"
#include "client/desktop/management/host_list_model.h"
#include "client/router/router_session.h"

namespace Ui {
class RouterGroupWidget;
} // namespace Ui

class RouterGroupWidget final : public ContentWidget
{
    Q_OBJECT

public:
    explicit RouterGroupWidget(QWidget* parent = nullptr);
    ~RouterGroupWidget() final;

    void showGroup(qint64 workspace_id, qint64 group_id);

    bool hasSelectedHost() const;
    RouterHost selectedHost() const;
    HostConfig selectedHostConfig() const;
    QList<RouterHost> selectedHosts() const;
    QList<RouterHost> selectedOnlineHosts() const;

    // ContentWidget implementation.
    QVariantMap saveState() final;
    void restoreState(const QVariantMap& state) final;
    bool canReload() const final { return true; }
    void reload() final;

    QString mimeType() const { return mime_type_; }

public slots:
    void onEditHost();

signals:
    void sig_currentChanged();
    void sig_contextMenu(const QPoint& global_pos);
    void sig_activated();

protected:
    // QObject implementation.
    bool eventFilter(QObject* watched, QEvent* event) final;

private slots:
    void onHostListReceived(const RouterHostList& list);
    void onPageSizeChanged(int index);
    void onPageChanged(int index);
    void onPrevClicked();
    void onNextClicked();
    void onSortChanged();
    void onHeaderContextMenu(const QPoint& pos);
    void onHostContextMenu(const QPoint& pos);

private:
    void fetchHosts(RouterSession::CachePolicy policy);
    void updateCountLabel();
    void updatePagination();
    void startDrag();

    std::unique_ptr<Ui::RouterGroupWidget> ui;
    qint64 workspace_id_ = 0;
    qint64 group_id_ = 0;
    QString mime_type_;
    QPoint start_pos_;

    HostListModel* model_ = nullptr;
    PageModel hosts_page_;
    quint64 last_request_ = 0;

    Q_DISABLE_COPY_MOVE(RouterGroupWidget)
};

#endif // CLIENT_DESKTOP_MANAGEMENT_ROUTER_GROUP_WIDGET_H
