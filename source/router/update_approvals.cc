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

#include "router/update_approvals.h"

#include "base/logging.h"
#include "base/version_constants.h"
#include "base/update/update_channel.h"
#include "proto/router_constants.h"

//--------------------------------------------------------------------------------------------------
UpdateApprovals::UpdateApprovals(
    const QList<Approval>& approvals, const ChannelReadyVersions& offered_versions,
    const ChannelReadyVersions& ready_versions)
    : approvals_(approvals),
      offered_versions_(offered_versions),
      ready_versions_(ready_versions)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
QList<QVersionNumber> UpdateApprovals::offeredAndApprovedVersions() const
{
    QList<QVersionNumber> versions;

    for (const QList<QVersionNumber>& channel_versions : std::as_const(offered_versions_))
        versions.append(channel_versions);

    // An approved version stays in the list when its release is no longer ready.
    for (const Approval& approval : std::as_const(approvals_))
        versions.emplaceBack(approval.version);

    std::sort(versions.rbegin(), versions.rend());
    versions.erase(std::unique(versions.begin(), versions.end()), versions.end());

    return versions;
}

//--------------------------------------------------------------------------------------------------
QVersionNumber UpdateApprovals::approvedVersion(const QString& channel) const
{
    QVersionNumber approved_version;

    for (const Approval& approval : std::as_const(approvals_))
    {
        if (UpdateChannel::isSameOrMoreStable(approval.channel, channel) &&
            approval.version > approved_version)
        {
            approved_version = approval.version;
        }
    }

    return approved_version;
}

//--------------------------------------------------------------------------------------------------
bool UpdateApprovals::isOffered(const QVersionNumber& version, const QString& channel) const
{
    return offered_versions_.value(channel).contains(version);
}

//--------------------------------------------------------------------------------------------------
bool UpdateApprovals::isApproved(const QVersionNumber& version, const QString& channel) const
{
    if (version.isNull() || version > approvedVersion(channel))
        return false;

    if (ready_versions_.value(channel).contains(version))
        return true;

    return std::any_of(approvals_.cbegin(), approvals_.cend(),
        [&version, &channel](const Approval& approval)
    {
        return approval.version == version &&
               UpdateChannel::isSameOrMoreStable(approval.channel, channel);
    });
}

//--------------------------------------------------------------------------------------------------
std::string_view UpdateApprovals::approve(const QVersionNumber& version, const QString& channel)
{
    if (!UpdateChannel::isValid(channel))
    {
        LOG(ERROR) << "Unknown update channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    if (version.isNull())
    {
        LOG(ERROR) << "Invalid version to approve for channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    // A host updated to a version newer than the router would be newer than its router.
    if (version > kCurrentVersion)
    {
        LOG(ERROR) << "Version" << version << "is newer than the router" << kCurrentVersion;
        return proto::router::kErrorInvalidData;
    }

    // Versions only grow, so a version not newer than the approved one is approved already.
    if (version <= approvedVersion(channel))
    {
        LOG(ERROR) << "Version" << version << "is approved for channel" << channel << "already";
        return proto::router::kErrorInvalidData;
    }

    if (!isOffered(version, channel))
    {
        LOG(ERROR) << "Version" << version << "is not offered to channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    setApproval(version, channel);

    LOG(INFO) << "Version" << version << "approved for channel" << channel;
    return proto::router::kErrorOk;
}

//--------------------------------------------------------------------------------------------------
std::string_view UpdateApprovals::revoke(const QVersionNumber& version, const QString& channel)
{
    if (!UpdateChannel::isValid(channel))
    {
        LOG(ERROR) << "Unknown update channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    if (version.isNull())
    {
        LOG(ERROR) << "Invalid version to revoke for channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    if (version > approvedVersion(channel))
    {
        LOG(ERROR) << "Version" << version << "is not approved for channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    const QStringList revoked_channels = UpdateChannel::sameAndMoreStable(channel);

    QList<QVersionNumber> approved_versions;
    for (const QString& revoked_channel : revoked_channels)
        approved_versions.emplaceBack(approvedVersion(revoked_channel));

    const QString less_stable_channel = UpdateChannel::nextLessStable(channel);

    for (auto it = approvals_.begin(); it != approvals_.end();)
    {
        if (it->version < version || !UpdateChannel::isSameOrMoreStable(it->channel, channel))
        {
            ++it;
        }
        else if (less_stable_channel.isEmpty())
        {
            it = approvals_.erase(it);
        }
        else
        {
            it->channel = less_stable_channel;
            ++it;
        }
    }

    // A version a channel offers before |version| was approved together with it and stays approved.
    for (qsizetype i = 0; i < revoked_channels.size(); ++i)
    {
        const QString& revoked_channel = revoked_channels[i];
        const QList<QVersionNumber> ready_versions = ready_versions_.value(revoked_channel);

        QVersionNumber previous_version;
        for (const QVersionNumber& ready_version : ready_versions)
        {
            if (ready_version < version && ready_version > previous_version)
                previous_version = ready_version;
        }

        if (approved_versions[i] < version || previous_version.isNull())
            continue;

        if (approvedVersion(revoked_channel) >= previous_version)
            continue;

        setApproval(previous_version, revoked_channel);
    }

    LOG(INFO) << "Version" << version << "and the newer ones revoked for channel" << channel;
    return proto::router::kErrorOk;
}

//--------------------------------------------------------------------------------------------------
bool UpdateApprovals::isApprovalUsed(
    const Approval& approval, const proto::router::HostList& hosts) const
{
    const QStringList approved_channels = UpdateChannel::sameAndLessStable(approval.channel);

    for (const QString& approved_channel : approved_channels)
    {
        if (approvedVersion(approved_channel) == approval.version)
            return true;
    }

    for (const proto::router::Host& host : hosts.host())
    {
        if (!approved_channels.contains(QString::fromStdString(host.update_channel())))
            continue;

        const QVersionNumber host_version(
            QVersionNumber::fromString(QString::fromStdString(host.version())));
        const QVersionNumber release_version(
            host_version.majorVersion(), host_version.minorVersion(), host_version.microVersion());

        if (release_version == approval.version)
            return true;
    }

    return false;
}

//--------------------------------------------------------------------------------------------------
bool UpdateApprovals::removeUnusedApprovals(const proto::router::HostList& hosts)
{
    QList<Approval> used_approvals;

    for (const Approval& approval : std::as_const(approvals_))
    {
        if (isApprovalUsed(approval, hosts))
            used_approvals.emplaceBack(approval);
        else
            LOG(INFO) << "Approval of version" << approval.version << "removed";
    }

    if (used_approvals.size() == approvals_.size())
        return false;

    approvals_ = used_approvals;
    return true;
}

//--------------------------------------------------------------------------------------------------
void UpdateApprovals::setApproval(const QVersionNumber& version, const QString& channel)
{
    for (Approval& approval : approvals_)
    {
        if (approval.version == version)
        {
            approval.channel = channel;
            return;
        }
    }

    approvals_.emplaceBack(version, channel);
}
