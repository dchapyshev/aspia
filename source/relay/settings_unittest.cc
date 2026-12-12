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

#include "relay/settings.h"

#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

class RelaySettingsTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(temp_dir_.isValid());
        file_path_ = temp_dir_.path() + "/relay.conf";
        qputenv("ASPIA_RELAY_CONFIG_FILE", file_path_.toLocal8Bit());
    }

    void TearDown() override
    {
        qunsetenv("ASPIA_RELAY_CONFIG_FILE");
    }

    void writeConfig(const QByteArray& content)
    {
        QFile file(file_path_);
        ASSERT_TRUE(file.open(QFile::WriteOnly));
        ASSERT_EQ(file.write(content), content.size());
    }

    QTemporaryDir temp_dir_;
    QString file_path_;
};

//--------------------------------------------------------------------------------------------------
TEST_F(RelaySettingsTest, UpdateChannelDefaultsToStable)
{
    EXPECT_EQ(Settings().updateChannel(), "stable");
}

//--------------------------------------------------------------------------------------------------
TEST_F(RelaySettingsTest, UpdateChannelReadBack)
{
    writeConfig("[update]\nchannel=beta\n");
    EXPECT_EQ(Settings().updateChannel(), "beta");
}

//--------------------------------------------------------------------------------------------------
// An empty channel means the default one, as on the client and the host.
TEST_F(RelaySettingsTest, EmptyUpdateChannelIsStable)
{
    writeConfig("[update]\nchannel=\n");
    EXPECT_EQ(Settings().updateChannel(), "stable");
}

//--------------------------------------------------------------------------------------------------
TEST_F(RelaySettingsTest, UnknownUpdateChannelIsStable)
{
    writeConfig("[update]\nchannel=betta\n");
    EXPECT_EQ(Settings().updateChannel(), "stable");
}
