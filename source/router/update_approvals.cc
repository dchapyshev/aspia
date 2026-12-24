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

    // The hosts of a channel get only the newest approved version of the channel.
    if (version <= approvedVersion(channel))
    {
        LOG(ERROR) << "Version" << version << "is not newer than the version approved for channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    if (!isOffered(version, channel))
    {
        LOG(ERROR) << "Version" << version << "is not offered to channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    setApproval(version, channel);

    // The rules of a channel can give other versions that a host must install before |version|.
    // These versions get the approval at the same time.
    const QStringList approved_channels = UpdateChannel::sameAndLessStable(channel);
    for (const QString& approved_channel : approved_channels)
    {
        const QList<QVersionNumber> ready_versions = ready_versions_.value(approved_channel);
        for (const QVersionNumber& ready_version : ready_versions)
        {
            if (ready_version >= version || isApproved(ready_version, approved_channel))
                continue;

            setApproval(ready_version, approved_channel);
            LOG(INFO) << "Version" << ready_version << "approved for channel" << approved_channel
                      << "together with version" << version;
        }
    }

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

    auto revoked_approval = std::find_if(approvals_.begin(), approvals_.end(),
        [&version, &channel](const Approval& approval)
    {
        return approval.version == version && UpdateChannel::isSameOrMoreStable(approval.channel, channel);
    });

    if (revoked_approval == approvals_.end())
    {
        LOG(ERROR) << "Version" << version << "is not approved for channel" << channel;
        return proto::router::kErrorInvalidData;
    }

    const QString less_stable_channel = UpdateChannel::nextLessStable(channel);

    if (less_stable_channel.isEmpty())
        approvals_.erase(revoked_approval);
    else
        revoked_approval->channel = less_stable_channel;

    LOG(INFO) << "Version" << version << "revoked for channel" << channel;
    return proto::router::kErrorOk;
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
