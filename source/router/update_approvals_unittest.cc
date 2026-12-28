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

#include <gtest/gtest.h>

#include "base/build_config.h"
#include "base/version_constants.h"
#include "proto/router_constants.h"

namespace {

//--------------------------------------------------------------------------------------------------
QVersionNumber versionAfterRouter()
{
    return QVersionNumber(
        kCurrentVersion.majorVersion(), kCurrentVersion.minorVersion(), kCurrentVersion.microVersion() + 1);
}

//--------------------------------------------------------------------------------------------------
UpdateApprovals::ChannelReadyVersions readyVersions(const QList<QVersionNumber>& stable_versions,
    const QList<QVersionNumber>& beta_versions, const QList<QVersionNumber>& alpha_versions)
{
    UpdateApprovals::ChannelReadyVersions ready_versions;
    ready_versions.insert(kStableUpdateChannel, stable_versions);
    ready_versions.insert(kBetaUpdateChannel, beta_versions);
    ready_versions.insert(kAlphaUpdateChannel, alpha_versions);
    return ready_versions;
}

//--------------------------------------------------------------------------------------------------
UpdateApprovals::ChannelReadyVersions readyVersions(const QList<QVersionNumber>& versions)
{
    return readyVersions(versions, versions, versions);
}

//--------------------------------------------------------------------------------------------------
// The versions the rules of a channel lead to are released into it and into the less stable ones.
UpdateApprovals makeApprovals(const QList<UpdateApprovals::Approval>& approvals,
                              const UpdateApprovals::ChannelReadyVersions& ready_versions)
{
    UpdateApprovals::ChannelReadyVersions offered_versions;
    QList<QVersionNumber> versions;

    for (QLatin1StringView channel : kUpdateChannels)
    {
        versions.append(ready_versions.value(channel));
        offered_versions.insert(channel, versions);
    }

    return UpdateApprovals(approvals, offered_versions, ready_versions);
}

} // namespace

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, NothingIsApprovedAtFirst)
{
    const UpdateApprovals approvals = makeApprovals({}, readyVersions({ QVersionNumber(3, 6, 1) }));

    for (QLatin1StringView channel : kUpdateChannels)
        EXPECT_TRUE(approvals.approvedVersion(channel).isNull()) << channel.data();
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, ApprovalForStableCoversAllChannels)
{
    UpdateApprovals approvals = makeApprovals({}, readyVersions({ QVersionNumber(3, 6, 1) }));

    ASSERT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kStableUpdateChannel), proto::router::kErrorOk);

    for (QLatin1StringView channel : kUpdateChannels)
        EXPECT_EQ(approvals.approvedVersion(channel), QVersionNumber(3, 6, 1)) << channel.data();
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, ApprovalForBetaCoversAlpha)
{
    UpdateApprovals approvals = makeApprovals({}, readyVersions({ QVersionNumber(3, 6, 1) }));

    ASSERT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kBetaUpdateChannel), proto::router::kErrorOk);

    EXPECT_TRUE(approvals.approvedVersion(kStableUpdateChannel).isNull());
    EXPECT_EQ(approvals.approvedVersion(kBetaUpdateChannel), QVersionNumber(3, 6, 1));
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 6, 1));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, ChannelOfVersionIsReplaced)
{
    UpdateApprovals approvals = makeApprovals({ { QVersionNumber(3, 6, 1), QString(kAlphaUpdateChannel) } },
                              readyVersions({ QVersionNumber(3, 6, 1) }));

    ASSERT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kStableUpdateChannel), proto::router::kErrorOk);

    ASSERT_EQ(approvals.approvals().size(), 1);
    EXPECT_EQ(approvals.approvals().constFirst().channel, kStableUpdateChannel);
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, ApprovedVersionIsRefused)
{
    UpdateApprovals approvals = makeApprovals({ { QVersionNumber(3, 6, 1), QString(kBetaUpdateChannel) } },
                              readyVersions({ QVersionNumber(3, 6, 1) }));

    EXPECT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kBetaUpdateChannel), proto::router::kErrorInvalidData);
    EXPECT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kAlphaUpdateChannel), proto::router::kErrorInvalidData);
    EXPECT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kStableUpdateChannel), proto::router::kErrorOk);
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, OlderVersionIsApprovedAgainAfterRevocation)
{
    const QList<QVersionNumber> versions =
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 6, 1), QVersionNumber(3, 7, 0) };

    for (const QVersionNumber& version : { QVersionNumber(3, 3, 5), QVersionNumber(3, 6, 1) })
    {
        for (QLatin1StringView channel : kUpdateChannels)
        {
            UpdateApprovals approvals = makeApprovals({
                { QVersionNumber(3, 3, 5), QString(kStableUpdateChannel) },
                { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
                { QVersionNumber(3, 7, 0), QString(kStableUpdateChannel) } }, readyVersions(versions));

            ASSERT_EQ(approvals.revoke(version, channel), proto::router::kErrorOk) << channel.data();
            EXPECT_FALSE(approvals.isApproved(version, channel)) << channel.data();

            ASSERT_EQ(approvals.approve(version, kStableUpdateChannel), proto::router::kErrorOk) << channel.data();

            ASSERT_EQ(approvals.approvals().size(), 3);
            for (const QVersionNumber& approved_version : versions)
                EXPECT_TRUE(approvals.isApproved(approved_version, kStableUpdateChannel)) << channel.data();

            for (QLatin1StringView approved_channel : kUpdateChannels)
                EXPECT_EQ(approvals.approvedVersion(approved_channel), QVersionNumber(3, 7, 0)) << channel.data();
        }
    }
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, VersionThatIsNotOfferedIsRefused)
{
    UpdateApprovals approvals = makeApprovals({}, readyVersions({ QVersionNumber(3, 3, 5) }));

    EXPECT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kStableUpdateChannel), proto::router::kErrorInvalidData);
    EXPECT_TRUE(approvals.approvals().isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, VersionNewerThanRouterIsRefused)
{
    UpdateApprovals approvals = makeApprovals({}, readyVersions({ kCurrentVersion, versionAfterRouter() }));

    EXPECT_EQ(approvals.approve(versionAfterRouter(), kBetaUpdateChannel), proto::router::kErrorInvalidData);
    EXPECT_EQ(approvals.approve(kCurrentVersion, kBetaUpdateChannel), proto::router::kErrorOk);
}

//--------------------------------------------------------------------------------------------------
// The empty channel takes a host out of the automatic updates, so nothing is approved for it.
TEST(UpdateApprovalsTest, UnknownChannelOrVersionIsRefused)
{
    UpdateApprovals approvals = makeApprovals({}, readyVersions({ QVersionNumber(3, 6, 1) }));

    for (const char* channel : { "", "nightly", "Stable" })
    {
        EXPECT_EQ(approvals.approve(QVersionNumber(3, 6, 1), channel), proto::router::kErrorInvalidData) << channel;
        EXPECT_TRUE(approvals.approvedVersion(channel).isNull()) << channel;
    }

    EXPECT_EQ(approvals.approve(QVersionNumber(), kStableUpdateChannel), proto::router::kErrorInvalidData);
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, VersionOfStableChannelIsOfferedToLessStableOnes)
{
    UpdateApprovals approvals = makeApprovals({}, readyVersions(
        { QVersionNumber(3, 6, 1) }, { QVersionNumber(3, 7, 0) }, { QVersionNumber(3, 7, 0) }));

    for (QLatin1StringView channel : kUpdateChannels)
        EXPECT_TRUE(approvals.isOffered(QVersionNumber(3, 6, 1), channel)) << channel.data();

    EXPECT_FALSE(approvals.isOffered(QVersionNumber(3, 7, 0), kStableUpdateChannel));
    EXPECT_TRUE(approvals.isOffered(QVersionNumber(3, 7, 0), kBetaUpdateChannel));
    EXPECT_TRUE(approvals.isOffered(QVersionNumber(3, 7, 0), kAlphaUpdateChannel));

    EXPECT_EQ(approvals.approve(QVersionNumber(3, 7, 0), kStableUpdateChannel), proto::router::kErrorInvalidData);
    ASSERT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kAlphaUpdateChannel), proto::router::kErrorOk);

    EXPECT_TRUE(approvals.approvedVersion(kBetaUpdateChannel).isNull());
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 6, 1));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, RevocationForStableLeavesBetaAndAlpha)
{
    UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kStableUpdateChannel) } }, readyVersions({}));

    ASSERT_EQ(approvals.revoke(QVersionNumber(3, 7, 0), kStableUpdateChannel), proto::router::kErrorOk);

    EXPECT_EQ(approvals.approvedVersion(kStableUpdateChannel), QVersionNumber(3, 6, 1));
    EXPECT_EQ(approvals.approvedVersion(kBetaUpdateChannel), QVersionNumber(3, 7, 0));
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 7, 0));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, RevocationForAlphaRemovesApproval)
{
    UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kBetaUpdateChannel) } }, readyVersions({}));

    ASSERT_EQ(approvals.revoke(QVersionNumber(3, 7, 0), kAlphaUpdateChannel), proto::router::kErrorOk);

    ASSERT_EQ(approvals.approvals().size(), 1);
    for (QLatin1StringView channel : kUpdateChannels)
        EXPECT_EQ(approvals.approvedVersion(channel), QVersionNumber(3, 6, 1)) << channel.data();
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, RevocationLeavesOtherVersions)
{
    UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 5, 0), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kBetaUpdateChannel) } }, readyVersions({}));

    ASSERT_EQ(approvals.revoke(QVersionNumber(3, 6, 1), kAlphaUpdateChannel), proto::router::kErrorOk);

    ASSERT_EQ(approvals.approvals().size(), 2);
    EXPECT_EQ(approvals.approvedVersion(kStableUpdateChannel), QVersionNumber(3, 5, 0));
    EXPECT_EQ(approvals.approvedVersion(kBetaUpdateChannel), QVersionNumber(3, 7, 0));
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 7, 0));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, RevocationReturnsChannelToOlderApprovedVersion)
{
    UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kAlphaUpdateChannel) } },
        readyVersions({ QVersionNumber(3, 6, 1) }, { QVersionNumber(3, 7, 1) }, { QVersionNumber(3, 7, 1) }));

    ASSERT_EQ(approvals.approve(QVersionNumber(3, 7, 1), kBetaUpdateChannel), proto::router::kErrorOk);

    ASSERT_EQ(approvals.approvals().size(), 3);
    EXPECT_EQ(approvals.approvedVersion(kBetaUpdateChannel), QVersionNumber(3, 7, 1));
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 7, 1));

    ASSERT_EQ(approvals.revoke(QVersionNumber(3, 7, 1), kAlphaUpdateChannel), proto::router::kErrorOk);

    EXPECT_EQ(approvals.approvedVersion(kStableUpdateChannel), QVersionNumber(3, 6, 1));
    EXPECT_EQ(approvals.approvedVersion(kBetaUpdateChannel), QVersionNumber(3, 6, 1));
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 7, 0));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, OlderVersionsOfRulesAreApprovedWithVersion)
{
    UpdateApprovals approvals = makeApprovals({}, readyVersions(
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 6, 1) }, { QVersionNumber(3, 3, 5), QVersionNumber(3, 7, 0) },
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 7, 0) }));

    ASSERT_EQ(approvals.approve(QVersionNumber(3, 7, 0), kBetaUpdateChannel), proto::router::kErrorOk);

    ASSERT_EQ(approvals.approvals().size(), 2);
    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 3, 5), kStableUpdateChannel));
    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 3, 5), kBetaUpdateChannel));
    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 3, 5), kAlphaUpdateChannel));
    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 6, 1), kBetaUpdateChannel));

    ASSERT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kStableUpdateChannel), proto::router::kErrorOk);

    ASSERT_EQ(approvals.approvals().size(), 3);
    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 3, 5), kStableUpdateChannel));

    ASSERT_EQ(approvals.revoke(QVersionNumber(3, 7, 0), kAlphaUpdateChannel), proto::router::kErrorOk);

    ASSERT_EQ(approvals.approvals().size(), 2);
    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 3, 5), kAlphaUpdateChannel));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, RevocationApprovesNothingNew)
{
    UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 3, 5), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kBetaUpdateChannel) } }, readyVersions(
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 6, 1) }, { QVersionNumber(3, 3, 5), QVersionNumber(3, 7, 0) },
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 7, 0) }));

    ASSERT_EQ(approvals.revoke(QVersionNumber(3, 7, 0), kBetaUpdateChannel), proto::router::kErrorOk);

    EXPECT_EQ(approvals.approvedVersion(kStableUpdateChannel), QVersionNumber(3, 3, 5));
    EXPECT_EQ(approvals.approvedVersion(kBetaUpdateChannel), QVersionNumber(3, 3, 5));
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 7, 0));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, InvalidRevocationIsRefused)
{
    UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kAlphaUpdateChannel) } }, readyVersions({}));

    EXPECT_EQ(approvals.revoke(QVersionNumber(3, 7, 0), kBetaUpdateChannel), proto::router::kErrorInvalidData);
    EXPECT_EQ(approvals.revoke(QVersionNumber(3, 6, 0), kAlphaUpdateChannel), proto::router::kErrorInvalidData);
    EXPECT_EQ(approvals.revoke(QVersionNumber(3, 6, 1), QString()), proto::router::kErrorInvalidData);
    EXPECT_EQ(approvals.revoke(QVersionNumber(3, 6, 1), "nightly"), proto::router::kErrorInvalidData);
    EXPECT_EQ(approvals.revoke(QVersionNumber(), kAlphaUpdateChannel), proto::router::kErrorInvalidData);

    EXPECT_EQ(approvals.approvedVersion(kStableUpdateChannel), QVersionNumber(3, 6, 1));
    EXPECT_EQ(approvals.approvedVersion(kBetaUpdateChannel), QVersionNumber(3, 6, 1));
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 7, 0));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, VersionIsApprovedForItsChannelAndLessStableOnes)
{
    const UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 7, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 8, 0), QString(kAlphaUpdateChannel) } }, readyVersions(
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 7, 1) }, { QVersionNumber(3, 3, 5), QVersionNumber(3, 7, 1) },
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 8, 0) }));

    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 3, 5), kStableUpdateChannel));
    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 7, 1), kStableUpdateChannel));
    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 8, 0), kStableUpdateChannel));
    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 8, 0), kBetaUpdateChannel));

    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 7, 1), kAlphaUpdateChannel));
    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 8, 0), kAlphaUpdateChannel));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateApprovalsTest, VersionOfAnotherChannelIsNotApproved)
{
    const UpdateApprovals approvals = makeApprovals({
        { QVersionNumber(3, 8, 0), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 5), QString(kAlphaUpdateChannel) } }, readyVersions(
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 8, 0) }, {}, {}));

    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 7, 5), kStableUpdateChannel));
    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 3, 5), ""));
    EXPECT_FALSE(approvals.isApproved(QVersionNumber(), kStableUpdateChannel));
}

//--------------------------------------------------------------------------------------------------
// A release stays released into its channels when the rules no longer lead to it.
TEST(UpdateApprovalsTest, VersionStaysOfferedAfterRulesGoPastIt)
{
    const UpdateApprovals::ChannelReadyVersions offered_versions = readyVersions(
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 6, 1), QVersionNumber(3, 7, 1) });
    const UpdateApprovals::ChannelReadyVersions ready_versions = readyVersions(
        { QVersionNumber(3, 3, 5), QVersionNumber(3, 7, 1) });

    UpdateApprovals approvals({}, offered_versions, ready_versions);

    for (QLatin1StringView channel : kUpdateChannels)
        EXPECT_TRUE(approvals.isOffered(QVersionNumber(3, 6, 1), channel)) << channel.data();

    ASSERT_EQ(approvals.approve(QVersionNumber(3, 6, 1), kStableUpdateChannel), proto::router::kErrorOk);
    EXPECT_EQ(approvals.approvedVersion(kAlphaUpdateChannel), QVersionNumber(3, 6, 1));
    EXPECT_TRUE(approvals.isApproved(QVersionNumber(3, 6, 1), kStableUpdateChannel));
    EXPECT_FALSE(approvals.isApproved(QVersionNumber(3, 7, 1), kStableUpdateChannel));

    EXPECT_EQ(approvals.offeredAndApprovedVersions(), (QList<QVersionNumber>{
        QVersionNumber(3, 7, 1), QVersionNumber(3, 6, 1), QVersionNumber(3, 3, 5) }));
}
