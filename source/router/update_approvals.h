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

#ifndef ROUTER_UPDATE_APPROVALS_H
#define ROUTER_UPDATE_APPROVALS_H

#include <QHash>

#include "proto/router_admin.h"
#include "router/storage/update_storage.h"

// The versions approved for the hosts of the update channels.
class UpdateApprovals
{
public:
    using Approval = UpdateStorage::Approval;
    using ChannelReadyVersions = QHash<QString, QList<QVersionNumber>>;

    // |offered_versions| are the ready versions released into each channel, |ready_versions| are the
    // ready versions the rules of each channel lead to.
    UpdateApprovals(const QList<Approval>& approvals, const ChannelReadyVersions& offered_versions,
                    const ChannelReadyVersions& ready_versions);
    ~UpdateApprovals() = default;

    const QList<Approval>& approvals() const { return approvals_; }

    // The newest version goes first.
    QList<QVersionNumber> offeredAndApprovedVersions() const;

    // The newest version approved for |channel|, null when there is none.
    QVersionNumber approvedVersion(const QString& channel) const;

    bool isOffered(const QVersionNumber& version, const QString& channel) const;

    // Whether the hosts of |channel| may be updated to |version|.
    bool isApproved(const QVersionNumber& version, const QString& channel) const;

    // Approves |version| for |channel| and the less stable channels. Returns a proto::router error code.
    std::string_view approve(const QVersionNumber& version, const QString& channel);

    // Revokes |version| and the newer versions for |channel| and the more stable channels. Returns a
    // proto::router error code.
    std::string_view revoke(const QVersionNumber& version, const QString& channel);

    // Whether |approval| is still the approved version of a channel or the version of one of |hosts|.
    bool isApprovalUsed(const Approval& approval, const proto::router::HostList& hosts) const;
    bool removeUnusedApprovals(const proto::router::HostList& hosts);

private:
    void setApproval(const QVersionNumber& version, const QString& channel);

    QList<Approval> approvals_;
    ChannelReadyVersions offered_versions_;
    ChannelReadyVersions ready_versions_;
};

#endif // ROUTER_UPDATE_APPROVALS_H
