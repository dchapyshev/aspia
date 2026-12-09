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

#ifndef ROUTER_WORKERS_HOST_WORKER_H
#define ROUTER_WORKERS_HOST_WORKER_H

#include <QString>

#include <functional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "base/scoped_qpointer.h"
#include "base/peer/host_id.h"
#include "base/threading/worker.h"
#include "proto/router_client.h"
#include "proto/router_host.h"
#include "proto/router_peer.h"

class Host;
class TcpServer;

class HostWorker final : public Worker
{
    Q_OBJECT

public:
    HostWorker();
    ~HostWorker() final;

    struct RemoveHostResult
    {
        std::string_view error_code;
        bool scheduled = false;
        bool online = false;
    };

    using TempHostListCallback = std::function<void(proto::router::TempHostList&&)>;
    using ResultCallback = std::function<void(bool)>;
    using RemoveHostCallback = std::function<void(RemoveHostResult&&)>;
    using ErrorCodeCallback = std::function<void(std::string_view)>;

    // Asynchronous request-response API. May be called from any thread: the request is processed
    // in the worker thread and |callback| runs in the caller thread. The callback is dropped if
    // |context| is destroyed before the response arrives.

    // Builds one page of the list of connected temporary hosts, ordered by temporary id. |portable|
    // picks the Quick Support hosts or the unapproved ones. A request without a valid page is answered
    // with "invalid_request".
    void requestTempHostList(bool portable, qint64 offset, qint64 count, QObject* context,
                             TempHostListCallback callback);

    // Disconnects the host |host_id|, or every connected host if |host_id| is kAllHostsId. The
    // callback receives false if |host_id| is not connected.
    void disconnectHost(HostId host_id, QObject* context, ResultCallback callback);

    // Schedules removal of |host_id| and, if the host is online, delivers the remove command
    // to it. A temporary host has nothing in the database and is only sent the command.
    void removeHost(HostId host_id, QObject* context, RemoveHostCallback callback);

    // Asks the online host |host_id| to check for updates. The callback receives false if
    // |host_id| is not connected.
    void updateHost(HostId host_id, QObject* context, ResultCallback callback);

    // Approves the temporary host |host_id|: persists its key and drops the temporary connection
    // so the host reconnects and receives its permanent id.
    void approveHost(HostId host_id, QObject* context, ErrorCodeCallback callback);

    // Delivers the connection offer to the host |host_id|.
    // Fire-and-forget: if the host has disconnected, the offer is dropped.
    void sendConnectionOffer(HostId host_id, const proto::router::ConnectionOffer& offer);

public slots:
    // Sends the update command with |params| to the host |host_id|. If the host has disconnected,
    // the command is dropped.
    void onUpdateHost(HostId host_id, const QByteArray& params);

signals:
    // Emitted from the worker thread when host state changes; |flags| are ClientWorker NOTIFY_* bits.
    void sig_notify(quint32 flags);

protected:
    // Worker implementation.
    void onPrepare() final;
    void onStart() final;
    void onStop() final;
    void onTimer(TimePoint now) final;

private slots:
    void onNewHostConnection();
    void onHostFinished();
    void onHostIdAssigned(HostId host_id);

private:
    void removeHostSession(Host* host);
    Host* hostByHostId(HostId host_id);
    void publishHostState(HostId host_id);
    void flushOfflineHosts();
    proto::router::TempHostList doTempHostList(bool portable, qint64 offset, qint64 count) const;
    bool doDisconnectHost(HostId host_id);
    RemoveHostResult doRemoveHost(HostId host_id);
    bool doUpdateHost(HostId host_id);
    std::string_view doApproveHost(HostId host_id);

    ScopedQPointer<TcpServer> server_;
    std::vector<Host*> hosts_;

    // The holder of each assigned host id. At most one holder per id at any moment; a reconnecting
    // host displaces its stale predecessor. Kept next to |hosts_| so that lookups and duplicate
    // detection stay O(1) when thousands of hosts reconnect at once.
    std::unordered_map<HostId, Host*> hosts_by_id_;

    // The hosts that went away and are still marked online in the database. A storm of dropped
    // connections is written as one transaction instead of one per host.
    std::unordered_set<HostId> offline_hosts_;

    // When the queue of unacknowledged removals is swept next. Starts at the epoch, so the first
    // tick after the router comes up does it.
    TimePoint next_removal_sweep_;

    friend class HostWorkerTestPeer;
    Q_DISABLE_COPY_MOVE(HostWorker)
};

#endif // ROUTER_WORKERS_HOST_WORKER_H
