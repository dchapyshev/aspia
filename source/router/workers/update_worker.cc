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

#include "router/workers/update_worker.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>

#include "base/build_config.h"
#include "base/version_constants.h"
#include "base/net/net_utils.h"
#include "base/net/tcp_server.h"
#include "proto/router_constants.h"
#include "proto/router_update.h"
#include "router/settings.h"
#include "router/update_instance.h"
#include "router/storage/host_store.h"
#include "router/workers/host_worker.h"

namespace {

const Seconds kTimerInterval{ 1 };
const Minutes kUpdateTimeout{ 30 };
const Minutes kMirrorRetryInterval{ 30 };
const qsizetype kInstancesPerUpdate = 4;

//--------------------------------------------------------------------------------------------------
Hours mirrorUpdateInterval()
{
    return Hours(Settings::instance().updateMirrorCheckIntervalHours());
}

//--------------------------------------------------------------------------------------------------
QList<QByteArray> updatePublicKeys()
{
    QList<QByteArray> public_keys;
    for (QByteArrayView public_key : kUpdatePublicKeys)
        public_keys.emplaceBack(public_key.toByteArray());

    return public_keys;
}

} // namespace

//--------------------------------------------------------------------------------------------------
UpdateWorker::UpdateWorker()
    : Worker(Thread::AsioDispatcher, kTimerInterval)
{
    LOG(TRACE) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
UpdateWorker::~UpdateWorker()
{
    LOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::requestUpdateState(QObject* context, UpdateStateCallback callback)
{
    request(context, [this]() { return doRequestUpdateState(); }, std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::requestUpdateProgress(QObject* context, UpdateProgressCallback callback)
{
    request(context, [this]() { return doRequestUpdateProgress(); }, std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::approveVersion(const QString& version, const QString& channel, QObject* context,
                                  ErrorCodeCallback callback)
{
    request(context, [this, version, channel]() { return doApproveVersion(version, channel); }, std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::revokeVersion(const QString& version, const QString& channel, QObject* context,
                                 ErrorCodeCallback callback)
{
    request(context, [this, version, channel]() { return doRevokeVersion(version, channel); }, std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::checkUpdates(QObject* context, ErrorCodeCallback callback)
{
    request(context, [this]() { return doCheckUpdates(); }, std::move(callback));
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onPrepare()
{
    HostWorker* host_worker = findWorker<HostWorker>();
    CHECK(host_worker);
    connect(this, &UpdateWorker::sig_updateHost, host_worker, &HostWorker::onUpdateHost, Qt::QueuedConnection);

    if (!storage_.open(UpdateStorage::filePath()))
        LOG(ERROR) << "Unable to open the update storage";

    const Settings& settings = Settings::instance();

    if (!NetUtils::isValidListenInterface(settings.updateMirrorListenInterface()))
    {
        LOG(ERROR) << "Invalid listen interface of the update server";
        return;
    }

    if (!settings.updateMirrorPort())
    {
        LOG(ERROR) << "Invalid port of the update server";
        return;
    }

    const MlkemKeyPair key_pair = MlkemKeyPair::create();
    if (!key_pair.isValid())
    {
        LOG(ERROR) << "Unable to create the key of the update server, the update server is not started";
        return;
    }

    public_key_ = key_pair.publicKey();

    static constexpr int kMaxPendingConnections = 10;
    static constexpr int kMaxConnectionsPerMinute = 60;

    server_ = new TcpServer();
    connect(server_, &TcpServer::sig_newConnection, this, &UpdateWorker::onNewConnection);

    server_->setMlkemSeed(key_pair.seed());
    server_->setAnonymousAccess(
        ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_UPDATE);
    server_->setMaxPendingConnections(kMaxPendingConnections);
    server_->setMaxConnectionsPerMinute(kMaxConnectionsPerMinute);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onStart()
{
    const Settings& settings = Settings::instance();

    mirror_ = new UpdateMirror(UpdateMirror::directoryPath(), settings.updateAddress(), updatePublicKeys(),
                               settings.updateMirrorLeastStableChannel(), this);
    connect(mirror_, &UpdateMirror::sig_downloadFinished, this, &UpdateWorker::onDownloadFinished);

    max_updates_ = settings.updateMirrorMaxConcurrentUpdates();

    // Reading the mirror hashes every installer, so it waits until all the workers have started.
    QMetaObject::invokeMethod(this, &UpdateWorker::onUpdateMirror, Qt::QueuedConnection);

    next_mirror_update_ = Clock::now() + mirrorUpdateInterval();

    if (!server_)
        return;

    if (!server_->start(settings.updateMirrorPort(), settings.updateMirrorListenInterface()))
    {
        LOG(ERROR) << "Unable to start the update server";
        server_.reset();
        return;
    }

    LOG(INFO) << "Update server is listening on port" << settings.updateMirrorPort();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onStop()
{
    server_.reset();

    for (UpdateInstance* instance : std::as_const(instances_))
    {
        instance->disconnect();
        delete instance;
    }

    instances_.clear();
    updating_hosts_.clear();
    stalled_hosts_.clear();
    mirror_.reset();
    storage_.close();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onTimer(TimePoint now)
{
    if (now >= next_mirror_update_)
    {
        next_mirror_update_ = now + mirrorUpdateInterval();
        onUpdateMirror();
    }

    static constexpr Minutes kHostsUpdateInterval{ 1 };

    if (now >= next_hosts_update_)
    {
        next_hosts_update_ = now + kHostsUpdateInterval;
        updateHosts(now);
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onDownloadFinished(bool succeeded)
{
    if (succeeded)
        removeUnusedReleases();
    else
        next_mirror_update_ = std::min(next_mirror_update_, Clock::now() + kMirrorRetryInterval);

    emit sig_updateStateChanged();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onNewConnection()
{
    CHECK(server_);

    while (server_->hasReadyConnections())
    {
        ScopedQPointer<TcpChannel> channel(server_->nextReadyConnection());

        if (instances_.size() >= max_updates_ * kInstancesPerUpdate)
        {
            LOG(WARNING) << "Too many connections to the update server, connection of"
                         << channel->peerAddress() << "is dropped";
            continue;
        }

        const qsizetype address_instances = std::count_if(
            instances_.cbegin(), instances_.cend(), [&channel](const UpdateInstance* instance)
        {
            return instance->peerAddress() == channel->peerAddress();
        });

        if (address_instances >= max_updates_)
        {
            LOG(WARNING) << "Too many connections of" << channel->peerAddress()
                         << "to the update server, the connection is dropped";
            continue;
        }

        LOG(INFO) << "New connection to the update server:" << channel->peerAddress();

        UpdateInstance* instance = new UpdateInstance(*mirror_, channel.release(), this);
        instances_.emplaceBack(instance);
        connect(instance, &UpdateInstance::sig_manifestRequest, this, &UpdateWorker::onManifestRequest);
        connect(instance, &UpdateInstance::sig_downloadProgress, this, &UpdateWorker::onDownloadProgress);
        connect(instance, &UpdateInstance::sig_finished, this, &UpdateWorker::onInstanceFinished);
        instance->start();
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onManifestRequest(const proto::router::UpdateManifestRequest& request)
{
    UpdateInstance* instance = dynamic_cast<UpdateInstance*>(sender());
    CHECK(instance);

    auto it = findUpdatingHost(QString::fromStdString(request.update_guid()));
    if (it == updating_hosts_.end() || it->state != proto::router::UpdatingHost::STATE_COMMAND_SENT)
    {
        LOG(ERROR) << "Unknown or used guid of update:" << request.update_guid();
        removeInstance(instance);
        return;
    }

    LOG(INFO) << "Host" << it.key() << "has come for its update";

    it->state = proto::router::UpdatingHost::STATE_DOWNLOADING;
    instance->sendManifest(request);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onDownloadProgress(int percentage)
{
    UpdateInstance* instance = dynamic_cast<UpdateInstance*>(sender());
    CHECK(instance);

    auto it = findUpdatingHost(instance->updateGuid());
    if (it != updating_hosts_.end())
        it->progress = percentage;
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onInstanceFinished()
{
    UpdateInstance* instance = dynamic_cast<UpdateInstance*>(sender());
    CHECK(instance);

    LOG(INFO) << "Connection to the update server is closed";
    removeInstance(instance);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateMirror()
{
    if (Settings::instance().isUpdateMirrorOffline())
    {
        LOG(INFO) << "Updates are offline, the mirror is only read from its directory";
        removeUnusedApprovals();
        mirror_->findReadyReleases();
        emit sig_updateStateChanged();
        return;
    }

    mirror_->download();
}

//--------------------------------------------------------------------------------------------------
proto::router::UpdateState UpdateWorker::doRequestUpdateState()
{
    proto::router::UpdateState state;

    // The list shows no approval that nothing uses any more, whenever the mirror was updated last.
    removeUnusedApprovals();

    std::optional<UpdateApprovals> approvals = readApprovals();
    if (!approvals.has_value())
    {
        state.set_error_code(proto::router::kErrorInternalError);
        return state;
    }

    const QList<QVersionNumber> versions = approvals->offeredAndApprovedVersions();
    for (const QVersionNumber& version : versions)
    {
        proto::router::UpdateVersionState* version_state = state.add_version();
        version_state->set_version(version.toString().toStdString());

        for (QLatin1StringView channel_name : kUpdateChannels)
        {
            const QString channel = channel_name.toString();

            if (approvals->isOffered(version, channel))
                version_state->add_ready_channel(channel.toStdString());

            if (approvals->isApproved(version, channel))
                version_state->add_approved_channel(channel.toStdString());
        }
    }

    state.set_error_code(proto::router::kErrorOk);
    return state;
}

//--------------------------------------------------------------------------------------------------
proto::router::UpdateProgress UpdateWorker::doRequestUpdateProgress() const
{
    CHECK(mirror_);

    proto::router::UpdateProgress progress;

    const qint64 wall_now = secondsSinceEpoch();
    const TimePoint monotonic_now = Clock::now();

    for (auto it = updating_hosts_.cbegin(); it != updating_hosts_.cend(); ++it)
    {
        proto::router::UpdatingHost* updating_host = progress.add_host();
        updating_host->set_host_id(it.key());
        updating_host->set_computer_name(it->computer_name);
        updating_host->set_host_version(it->host_version.toString().toStdString());
        updating_host->set_target_version(it->target_version.toString().toStdString());
        updating_host->set_start_time(
            wall_now - DurationCast<Seconds>(monotonic_now - it->start_time).count());
        updating_host->set_state(it->state);
        updating_host->set_progress(it->progress);
    }

    *progress.mutable_download() = mirror_->downloadState();
    progress.set_error_code(proto::router::kErrorOk);
    return progress;
}

//--------------------------------------------------------------------------------------------------
std::string_view UpdateWorker::doApproveVersion(const QString& version, const QString& channel)
{
    std::optional<UpdateApprovals> approvals = readApprovals();
    if (!approvals.has_value())
        return proto::router::kErrorInternalError;

    const std::string_view error_code = approvals->approve(UpdateMirror::versionFromName(version), channel);
    if (error_code != proto::router::kErrorOk)
        return error_code;

    if (!storage_.setApprovals(approvals->approvals()))
        return proto::router::kErrorInternalError;

    emit sig_updateStateChanged();

    // The hosts of the channels are not kept waiting for the timer.
    updateHosts(Clock::now());
    return proto::router::kErrorOk;
}

//--------------------------------------------------------------------------------------------------
std::string_view UpdateWorker::doRevokeVersion(const QString& version, const QString& channel)
{
    // What a revocation leaves approved does not depend on when the mirror was updated last.
    removeUnusedApprovals();

    std::optional<UpdateApprovals> approvals = readApprovals();
    if (!approvals.has_value())
        return proto::router::kErrorInternalError;

    const std::string_view error_code = approvals->revoke(UpdateMirror::versionFromName(version), channel);
    if (error_code != proto::router::kErrorOk)
        return error_code;

    if (!storage_.setApprovals(approvals->approvals()))
        return proto::router::kErrorInternalError;

    emit sig_updateStateChanged();
    return proto::router::kErrorOk;
}

//--------------------------------------------------------------------------------------------------
std::string_view UpdateWorker::doCheckUpdates()
{
    CHECK(mirror_);

    LOG(INFO) << "Update check is requested";

    stalled_hosts_.clear();

    next_mirror_update_ = Clock::now() + mirrorUpdateInterval();
    onUpdateMirror();
    return proto::router::kErrorOk;
}

//--------------------------------------------------------------------------------------------------
std::optional<UpdateApprovals> UpdateWorker::readApprovals() const
{
    CHECK(mirror_);

    std::optional<QList<UpdateStorage::Approval>> approvals = storage_.approvals();
    if (!approvals.has_value())
    {
        LOG(ERROR) << "Unable to read the approvals";
        return std::nullopt;
    }

    UpdateApprovals::ChannelReadyVersions offered_versions;
    UpdateApprovals::ChannelReadyVersions ready_versions;

    for (QLatin1StringView channel : kUpdateChannels)
    {
        offered_versions.insert(channel.toString(), mirror_->offeredVersions(channel));
        ready_versions.insert(channel.toString(), mirror_->readyVersions(channel));
    }

    return UpdateApprovals(*approvals, offered_versions, ready_versions);
}

//--------------------------------------------------------------------------------------------------
std::optional<proto::router::HostList> UpdateWorker::readUpdatableHosts() const
{
    proto::router::HostList host_list;
    HostStore(Database::instance()).list(&host_list);
    if (host_list.error_code() != proto::router::kErrorOk)
        return std::nullopt;

    // An Android host does not install updates by command.
    for (int i = host_list.host_size() - 1; i >= 0; --i)
    {
        if (host_list.host(i).os_name().starts_with("Android"))
            host_list.mutable_host()->DeleteSubrange(i, 1);
    }

    return host_list;
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::removeUnusedApprovals()
{
    std::optional<UpdateApprovals> approvals = readApprovals();
    if (!approvals.has_value())
        return;

    std::optional<proto::router::HostList> host_list = readUpdatableHosts();
    if (!host_list.has_value())
    {
        LOG(ERROR) << "Unable to read the hosts, no approval is removed";
        return;
    }

    if (!approvals->removeUnusedApprovals(*host_list))
        return;

    if (!storage_.setApprovals(approvals->approvals()))
    {
        LOG(ERROR) << "Unable to write the approvals";
        return;
    }

    emit sig_updateStateChanged();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::removeUnusedReleases()
{
    removeUnusedApprovals();

    QList<QVersionNumber> used_versions;

    for (QLatin1StringView channel : kUpdateChannels)
    {
        std::optional<QList<QVersionNumber>> channel_versions = mirror_->channelVersions(channel);
        if (!channel_versions.has_value())
        {
            LOG(WARNING) << "Rules of channel" << channel << "are not valid, no release is removed";
            return;
        }

        used_versions.append(*channel_versions);
    }

    std::optional<QList<UpdateStorage::Approval>> approvals = storage_.approvals();
    if (!approvals.has_value())
    {
        LOG(ERROR) << "Approvals are unknown, no release is removed";
        return;
    }

    for (const UpdateStorage::Approval& approval : std::as_const(*approvals))
        used_versions.emplaceBack(approval.version);

    for (const UpdatingHost& host : std::as_const(updating_hosts_))
        used_versions.emplaceBack(host.target_version);

    const QList<QVersionNumber> release_versions = mirror_->releaseVersions();
    for (const QVersionNumber& version : release_versions)
    {
        if (!used_versions.contains(version))
            mirror_->removeRelease(version);
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::removeInstance(UpdateInstance* instance)
{
    auto it = findUpdatingHost(instance->updateGuid());
    if (it != updating_hosts_.end())
    {
        it->state = it->progress == 100 ?
            proto::router::UpdatingHost::STATE_INSTALLING : proto::router::UpdatingHost::STATE_FAILED;
    }

    instances_.removeOne(instance);
    instance->disconnect();
    instance->deleteLater();
}

//--------------------------------------------------------------------------------------------------
QMap<HostId, UpdateWorker::UpdatingHost>::iterator UpdateWorker::findUpdatingHost(const QString& update_guid)
{
    return std::find_if(updating_hosts_.begin(), updating_hosts_.end(), [&update_guid](const UpdatingHost& host)
    {
        return host.update_guid == update_guid;
    });
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::updateHosts(TimePoint now)
{
    if (!server_)
        return;

    const SharedHosts& shared_hosts = SharedHosts::instance();

    for (auto it = updating_hosts_.begin(); it != updating_hosts_.end();)
    {
        std::optional<SharedHosts::Host> host = shared_hosts.find(it.key());
        if (host.has_value() && host->version >= it->target_version)
        {
            it = updating_hosts_.erase(it);
        }
        else if (now - it->start_time >= kUpdateTimeout)
        {
            if (host.has_value())
            {
                LOG(WARNING) << "Host" << it.key() << "has not updated in time";
                stalled_hosts_.insert(it.key(), StalledHost{ host->version, it->target_version });
            }

            it = updating_hosts_.erase(it);
        }
        else
        {
            ++it;
        }
    }

    if (updating_hosts_.size() >= max_updates_)
        return;

    std::optional<UpdateApprovals> approvals = readApprovals();
    if (!approvals.has_value())
        return;

    QHash<QString, QVersionNumber> approved_versions;
    for (QLatin1StringView channel : kUpdateChannels)
    {
        const QVersionNumber approved_version = approvals->approvedVersion(channel);
        if (!approved_version.isNull())
            approved_versions.insert(channel, approved_version);
    }

    // Nothing is approved, so no host is to be updated.
    if (approved_versions.isEmpty())
        return;

    std::optional<proto::router::HostList> host_list = readUpdatableHosts();
    if (!host_list.has_value())
    {
        LOG(ERROR) << "Unable to read the hosts, no host is updated";
        return;
    }

    // The list goes from the most recently connected hosts, so a host that is rarely online gets a place
    // while it is here.
    for (const proto::router::Host& host : host_list->host())
    {
        const HostId host_id = host.host_id();
        const QString channel = QString::fromStdString(host.update_channel());

        auto approved_version = approved_versions.constFind(channel);
        if (approved_version == approved_versions.cend() || updating_hosts_.contains(host_id))
            continue;

        std::optional<SharedHosts::Host> online_host = shared_hosts.find(host_id);
        if (!online_host.has_value() || online_host->version < kVersion_3_8_0)
            continue;

        std::optional<QVersionNumber> target_version = mirror_->targetVersion(channel, online_host->version);
        if (!target_version.has_value())
        {
            LOG(ERROR) << "Rules of channel" << channel << "are not valid";
            approved_versions.remove(channel);
            continue;
        }

        if (target_version->isNull())
            continue;

        if (*target_version > *approved_version)
            target_version = *approved_version;

        if (*target_version <= online_host->version || !mirror_->isReady(*target_version))
            continue;

        // A host that did not update in time, for whatever reason, is left alone until its version or the
        // version it is updated to changes.
        auto stalled_host = stalled_hosts_.find(host_id);
        if (stalled_host != stalled_hosts_.end())
        {
            if (stalled_host->host_version == online_host->version && stalled_host->target_version == *target_version)
                continue;

            stalled_hosts_.erase(stalled_host);
        }

        sendUpdateCommand(host_id, *online_host, *target_version, now);

        if (updating_hosts_.size() >= max_updates_)
            return;
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::sendUpdateCommand(
    HostId host_id, const SharedHosts::Host& host, const QVersionNumber& target_version, TimePoint now)
{
    const QString update_guid = QUuid::createUuid().toString(QUuid::WithoutBraces);

    QJsonObject params;
    params.insert("guid", update_guid);
    params.insert("version", target_version.toString());
    params.insert("port", Settings::instance().updateMirrorPort());
    params.insert("key", QString::fromLatin1(public_key_.toBase64()));

    LOG(INFO) << "Host" << host_id << "of version" << host.version << "is updated to" << target_version;

    updating_hosts_.insert(
        host_id, UpdatingHost{ host.computer_name, host.version, target_version, now, update_guid });
    emit sig_updateHost(host_id, QJsonDocument(params).toJson(QJsonDocument::Compact));
}
