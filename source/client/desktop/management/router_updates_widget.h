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

#ifndef CLIENT_DESKTOP_MANAGEMENT_ROUTER_UPDATES_WIDGET_H
#define CLIENT_DESKTOP_MANAGEMENT_ROUTER_UPDATES_WIDGET_H

#include <memory>

#include "client/desktop/management/content_widget.h"

class QTimer;

namespace Ui {
class RouterUpdatesWidget;
} // namespace Ui

namespace proto::router {
class UpdateDownload;
class UpdateProgress;
class UpdateResult;
class UpdateState;
class UpdatingHost;
} // namespace proto::router

class RouterUpdatesWidget final : public ContentWidget
{
    Q_OBJECT

public:
    explicit RouterUpdatesWidget(QWidget* parent = nullptr);
    ~RouterUpdatesWidget() final;

    void showRouter();
    bool canChangeApproval() const;

    // ContentWidget implementation.
    QVariantMap saveState() final;
    void restoreState(const QVariantMap& state) final;
    bool canReload() const final { return true; }
    void reload() final;

public slots:
    void onChangeApproval();
    void onCheckUpdates();

signals:
    void sig_currentChanged();
    void sig_contextMenu(const QPoint& global_pos);

protected:
    // QWidget implementation.
    void showEvent(QShowEvent* event) final;
    void hideEvent(QHideEvent* event) final;

private slots:
    void onUpdateStateReceived(const proto::router::UpdateState& state);
    void onUpdateProgressReceived(const proto::router::UpdateProgress& progress);
    void onUpdateResultReceived(const proto::router::UpdateResult& result);
    void onContextMenu(const QPoint& pos);
    void onHeaderContextMenu(const QPoint& pos);

private:
    void fetchState();
    void fetchProgress();
    QString channelName(const QString& channel) const;
    QString channelNames(const QStringList& channels) const;
    QString approvalName(const QString& channel) const;
    QString hostStatus(const proto::router::UpdatingHost& host) const;
    void showDownloadStatus(const proto::router::UpdateDownload& download);
    void showStatus(const QString& icon_path, const QString& text);

    std::unique_ptr<Ui::RouterUpdatesWidget> ui;
    QTimer* progress_timer_ = nullptr;
    bool shown_ = false;
    bool load_error_shown_ = false;

    Q_DISABLE_COPY_MOVE(RouterUpdatesWidget)
};

#endif // CLIENT_DESKTOP_MANAGEMENT_ROUTER_UPDATES_WIDGET_H
