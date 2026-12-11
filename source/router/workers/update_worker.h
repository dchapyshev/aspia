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

#ifndef ROUTER_WORKERS_UPDATE_WORKER_H
#define ROUTER_WORKERS_UPDATE_WORKER_H

#include <QMap>

#include "base/peer/host_id.h"
#include "base/threading/worker.h"
#include "router/shared_hosts.h"
#include "router/update_approvals.h"
#include "router/update_mirror.h"

class TcpServer;
class UpdateInstance;

namespace proto::router {
class UpdateManifestRequest;
} // namespace proto::router

class UpdateWorker final : public Worker
{
    Q_OBJECT

public:
    UpdateWorker();
    ~UpdateWorker() final;

    using UpdateStateCallback = std::function<void(proto::router::UpdateState&&)>;
    using UpdatingHostListCallback = std::function<void(proto::router::UpdatingHostList&&)>;
    using ErrorCodeCallback = std::function<void(std::string_view)>;

    // Asynchronous request-response API of the admin sessions. Must be called from a worker thread:
    // the request is processed in the update worker thread and |callback| is invoked in the calling
    // thread, unless |context| is destroyed first.
    void requestUpdateState(QObject* context, UpdateStateCallback callback);
    void requestUpdatingHostList(QObject* context, UpdatingHostListCallback callback);
    void approveVersion(const QString& version, const QString& channel, QObject* context, ErrorCodeCallback callback);
    void revokeVersion(const QString& version, const QString& channel, QObject* context, ErrorCodeCallback callback);
    void checkUpdates(QObject* context, ErrorCodeCallback callback);

signals:
    void sig_updateHost(HostId host_id, const QByteArray& params);
    void sig_updateStateChanged();

protected:
    // Worker implementation.
    void onPrepare() final;
    void onStart() final;
    void onStop() final;
    void onTimer(TimePoint now) final;

private slots:
    void onDownloadFinished(bool succeeded);
    void onNewConnection();
    void onManifestRequest(const proto::router::UpdateManifestRequest& request);
    void onDownloadProgress(int percentage);
    void onInstanceFinished();
    void onUpdateMirror();

private:
    struct UpdatingHost
    {
        std::string computer_name;
        QVersionNumber host_version;
        QVersionNumber target_version;
        TimePoint start_time;
        QString update_guid;
        proto::router::UpdatingHost::State state = proto::router::UpdatingHost::STATE_COMMAND_SENT;
        int progress = 0;
    };

    proto::router::UpdateState doRequestUpdateState();
    proto::router::UpdatingHostList doRequestUpdatingHostList() const;
    std::string_view doApproveVersion(const QString& version, const QString& channel);
    std::string_view doRevokeVersion(const QString& version, const QString& channel);
    std::string_view doCheckUpdates();
    std::optional<UpdateApprovals> readApprovals() const;
    std::optional<proto::router::HostList> readUpdatableHosts() const;
    void removeUnusedApprovals();
    void removeUnusedReleases();
    void removeInstance(UpdateInstance* instance);
    QMap<HostId, UpdatingHost>::iterator findUpdatingHost(const QString& update_guid);
    void updateHosts(TimePoint now);
    void sendUpdateCommand(HostId host_id, const SharedHosts::Host& host, const QVersionNumber& target_version,
                           TimePoint now);

    UpdateStorage storage_;
    ScopedQPointer<UpdateMirror> mirror_;
    ScopedQPointer<TcpServer> server_;
    QByteArray public_key_;
    QList<UpdateInstance*> instances_;
    qsizetype max_updates_ = 0;
    TimePoint next_mirror_update_;
    TimePoint next_hosts_update_;

    // The hosts sent the update command, with the version they are updated to. A host keeps its place
    // until it comes with that version or the time runs out, offline or not.
    QMap<HostId, UpdatingHost> updating_hosts_;

    struct StalledHost
    {
        QVersionNumber host_version;
        QVersionNumber target_version;
    };

    // The hosts that did not update in time, with the version they stayed on and the one they were
    // updated to. A host is not sent the command again while both are the same.
    QHash<HostId, StalledHost> stalled_hosts_;

    Q_DISABLE_COPY_MOVE(UpdateWorker)
};

#endif // ROUTER_WORKERS_UPDATE_WORKER_H
