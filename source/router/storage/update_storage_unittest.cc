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

#include "router/storage/update_storage.h"

#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "base/build_config.h"

class UpdateStorageTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(temp_dir_.isValid());
        file_path_ = temp_dir_.path() + "/updates.db3";
        ASSERT_TRUE(storage_.open(file_path_));
    }

    QTemporaryDir temp_dir_;
    QString file_path_;
    UpdateStorage storage_;
};

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateStorageTest, NewStorageHasNoApprovals)
{
    std::optional<QList<UpdateStorage::Approval>> approvals = storage_.approvals();
    ASSERT_TRUE(approvals.has_value());
    EXPECT_TRUE(approvals->isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateStorageTest, ApprovalsAreWrittenAndRead)
{
    ASSERT_TRUE(storage_.setApprovals({
        { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kAlphaUpdateChannel) } }));

    std::optional<QList<UpdateStorage::Approval>> approvals = storage_.approvals();
    ASSERT_TRUE(approvals.has_value());
    ASSERT_EQ(approvals->size(), 2);

    for (const UpdateStorage::Approval& approval : std::as_const(*approvals))
    {
        if (approval.version == QVersionNumber(3, 6, 1))
            EXPECT_EQ(approval.channel, kStableUpdateChannel);
        else
            EXPECT_EQ(approval.channel, kAlphaUpdateChannel);
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateStorageTest, WrittenApprovalsReplaceOldOnes)
{
    ASSERT_TRUE(storage_.setApprovals({
        { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) },
        { QVersionNumber(3, 7, 0), QString(kAlphaUpdateChannel) } }));
    ASSERT_TRUE(storage_.setApprovals({ { QVersionNumber(3, 7, 0), QString(kBetaUpdateChannel) } }));

    std::optional<QList<UpdateStorage::Approval>> approvals = storage_.approvals();
    ASSERT_TRUE(approvals.has_value());
    ASSERT_EQ(approvals->size(), 1);
    EXPECT_EQ(approvals->constFirst().version, QVersionNumber(3, 7, 0));
    EXPECT_EQ(approvals->constFirst().channel, kBetaUpdateChannel);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateStorageTest, InvalidApprovalIsRefused)
{
    ASSERT_TRUE(storage_.setApprovals({ { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) } }));

    EXPECT_FALSE(storage_.setApprovals({ { QVersionNumber(), QString(kStableUpdateChannel) } }));
    EXPECT_FALSE(storage_.setApprovals({ { QVersionNumber(3, 7, 0), QString() } }));

    std::optional<QList<UpdateStorage::Approval>> approvals = storage_.approvals();
    ASSERT_TRUE(approvals.has_value());
    ASSERT_EQ(approvals->size(), 1);
    EXPECT_EQ(approvals->constFirst().version, QVersionNumber(3, 6, 1));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateStorageTest, ApprovalsSurviveReopen)
{
    ASSERT_TRUE(storage_.setApprovals({ { QVersionNumber(3, 6, 1), QString(kBetaUpdateChannel) } }));

    storage_.close();
    EXPECT_FALSE(storage_.isValid());
    ASSERT_TRUE(storage_.open(file_path_));

    std::optional<QList<UpdateStorage::Approval>> approvals = storage_.approvals();
    ASSERT_TRUE(approvals.has_value());
    ASSERT_EQ(approvals->size(), 1);
    EXPECT_EQ(approvals->constFirst().version, QVersionNumber(3, 6, 1));
    EXPECT_EQ(approvals->constFirst().channel, kBetaUpdateChannel);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateStorageTest, ClosedStorageRefusesEverything)
{
    storage_.close();

    EXPECT_FALSE(storage_.setApprovals({ { QVersionNumber(3, 6, 1), QString(kStableUpdateChannel) } }));
    EXPECT_FALSE(storage_.approvals().has_value());
}
