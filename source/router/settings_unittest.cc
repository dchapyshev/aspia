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

#include "router/settings.h"

#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "base/crypto/secure_byte_array.h"

class RouterSettingsTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(temp_dir_.isValid());
        file_path_ = temp_dir_.path() + "/router.conf";
        qputenv("ASPIA_ROUTER_CONFIG_FILE", file_path_.toLocal8Bit());
    }

    void TearDown() override
    {
        qunsetenv("ASPIA_ROUTER_CONFIG_FILE");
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
// A configuration written before the access log existed keeps the entries for the default period.
TEST_F(RouterSettingsTest, AccessLogDaysDefaultToFortyFive)
{
    EXPECT_EQ(Settings().accessLogDays(), 45);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, AccessLogDaysReadBack)
{
    {
        Settings settings;
        settings.setAccessLogDays(30);
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().accessLogDays(), 30);
}

//--------------------------------------------------------------------------------------------------
// --create-config writes the key with its default, so an administrator finds it in the file.
TEST_F(RouterSettingsTest, ResetWritesTheDefaultAccessLogDays)
{
    {
        Settings settings;
        settings.setAccessLogDays(30);
        settings.reset();
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().accessLogDays(), 45);

    QFile file(file_path_);
    ASSERT_TRUE(file.open(QFile::ReadOnly));
    EXPECT_TRUE(file.readAll().contains("access_log_days"));
}

//--------------------------------------------------------------------------------------------------
// A wrong number in the file does not stop the router. It is taken as the nearest bound of the range.
TEST_F(RouterSettingsTest, AccessLogDaysOutOfRangeAreClamped)
{
    const struct { const char* value; int days; } kCases[] = {
        { "0", 1 },
        { "-5", 1 },
        { "1", 1 },
        { "365", 365 },
        { "366", 365 },
        { "100000", 365 }
    };

    for (const auto& test_case : kCases)
    {
        writeConfig(QByteArray("[router]\naccess_log_days=") + test_case.value + "\n");
        EXPECT_EQ(Settings().accessLogDays(), test_case.days) << test_case.value;
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, AccessLogDaysThatAreNotANumberAreTheDefault)
{
    writeConfig("[router]\naccess_log_days=abc\n");
    EXPECT_EQ(Settings().accessLogDays(), 45);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, DeviceTokenDaysDefaultToFourteen)
{
    EXPECT_EQ(Settings().deviceTokenDays(), 14);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, DeviceTokenDaysReadBack)
{
    {
        Settings settings;
        settings.setDeviceTokenDays(30);
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().deviceTokenDays(), 30);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, ResetWritesTheDefaultDeviceTokenDays)
{
    {
        Settings settings;
        settings.setDeviceTokenDays(30);
        settings.reset();
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().deviceTokenDays(), 14);

    QFile file(file_path_);
    ASSERT_TRUE(file.open(QFile::ReadOnly));
    EXPECT_TRUE(file.readAll().contains("device_token_days"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, DeviceTokenDaysOutOfRangeAreClamped)
{
    const struct { const char* value; int days; } kCases[] = {
        { "0", 1 },
        { "-5", 1 },
        { "1", 1 },
        { "30", 30 },
        { "31", 30 },
        { "100000", 30 }
    };

    for (const auto& test_case : kCases)
    {
        writeConfig(QByteArray("[router]\ndevice_token_days=") + test_case.value + "\n");
        EXPECT_EQ(Settings().deviceTokenDays(), test_case.days) << test_case.value;
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, DeviceTokenDaysThatAreNotANumberAreTheDefault)
{
    writeConfig("[router]\ndevice_token_days=abc\n");
    EXPECT_EQ(Settings().deviceTokenDays(), 14);
}

//--------------------------------------------------------------------------------------------------
// A configuration written before the key existed checks for updates once a day.
TEST_F(RouterSettingsTest, UpdateMirrorCheckIntervalDefaultsToADay)
{
    EXPECT_EQ(Settings().updateMirrorCheckIntervalHours(), 24);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateMirrorCheckIntervalReadBack)
{
    {
        Settings settings;
        settings.setUpdateMirrorCheckIntervalHours(6);
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().updateMirrorCheckIntervalHours(), 6);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, ResetWritesTheDefaultUpdateMirrorCheckInterval)
{
    {
        Settings settings;
        settings.setUpdateMirrorCheckIntervalHours(6);
        settings.reset();
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().updateMirrorCheckIntervalHours(), 24);

    QFile file(file_path_);
    ASSERT_TRUE(file.open(QFile::ReadOnly));
    EXPECT_TRUE(file.readAll().contains("check_interval_hours"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateMirrorCheckIntervalOutOfRangeIsClamped)
{
    const struct { const char* value; int hours; } kCases[] = {
        { "0", 1 },
        { "-5", 1 },
        { "1", 1 },
        { "24", 24 },
        { "25", 24 },
        { "100000", 24 }
    };

    for (const auto& test_case : kCases)
    {
        writeConfig(QByteArray("[update_mirror]\ncheck_interval_hours=") + test_case.value + "\n");
        EXPECT_EQ(Settings().updateMirrorCheckIntervalHours(), test_case.hours) << test_case.value;
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateMirrorCheckIntervalThatIsNotANumberIsTheDefault)
{
    writeConfig("[update_mirror]\ncheck_interval_hours=abc\n");
    EXPECT_EQ(Settings().updateMirrorCheckIntervalHours(), 24);
}

//--------------------------------------------------------------------------------------------------
// A configuration written before the key existed mirrors the stable updates only.
TEST_F(RouterSettingsTest, UpdateMirrorLeastStableChannelDefaultsToStable)
{
    EXPECT_EQ(Settings().updateMirrorLeastStableChannel(), "stable");
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateMirrorLeastStableChannelReadBack)
{
    for (const char* channel : { "stable", "beta", "alpha" })
    {
        {
            Settings settings;
            settings.setUpdateMirrorLeastStableChannel(channel);
            ASSERT_TRUE(settings.sync());
        }

        EXPECT_EQ(Settings().updateMirrorLeastStableChannel(), channel);
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, ResetWritesTheDefaultUpdateMirrorLeastStableChannel)
{
    {
        Settings settings;
        settings.setUpdateMirrorLeastStableChannel("alpha");
        settings.reset();
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().updateMirrorLeastStableChannel(), "stable");

    QFile file(file_path_);
    ASSERT_TRUE(file.open(QFile::ReadOnly));
    EXPECT_TRUE(file.readAll().contains("least_stable_channel=stable"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UnknownUpdateMirrorLeastStableChannelIsTheDefault)
{
    for (const char* channel : { "", "nightly", "Beta" })
    {
        writeConfig(QByteArray("[update_mirror]\nleast_stable_channel=") + channel + "\n");
        EXPECT_EQ(Settings().updateMirrorLeastStableChannel(), "stable") << channel;
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateMirrorMaxConcurrentUpdatesDefaultToThree)
{
    EXPECT_EQ(Settings().updateMirrorMaxConcurrentUpdates(), 3);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateMirrorMaxConcurrentUpdatesReadBack)
{
    {
        Settings settings;
        settings.setUpdateMirrorMaxConcurrentUpdates(5);
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().updateMirrorMaxConcurrentUpdates(), 5);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, ResetWritesTheDefaultUpdateMirrorMaxConcurrentUpdates)
{
    {
        Settings settings;
        settings.setUpdateMirrorMaxConcurrentUpdates(10);
        settings.reset();
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings().updateMirrorMaxConcurrentUpdates(), 3);

    QFile file(file_path_);
    ASSERT_TRUE(file.open(QFile::ReadOnly));
    EXPECT_TRUE(file.readAll().contains("max_concurrent_updates=3"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateMirrorMaxConcurrentUpdatesOutOfRangeAreClamped)
{
    const struct { int written; int count; } kCases[] = {
        { 0, 1 },
        { -5, 1 },
        { 1, 1 },
        { 10, 10 },
        { 11, 10 },
        { 100000, 10 }
    };

    for (const auto& test_case : kCases)
    {
        {
            Settings settings;
            settings.setUpdateMirrorMaxConcurrentUpdates(test_case.written);
            ASSERT_TRUE(settings.sync());
        }

        EXPECT_EQ(Settings().updateMirrorMaxConcurrentUpdates(), test_case.count) << test_case.written;
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, InstanceKeepsWhatLoadRead)
{
    {
        Settings settings;
        settings.setAccessLogDays(30);
        ASSERT_TRUE(settings.sync());
    }

    Settings::load();
    EXPECT_EQ(Settings::instance().accessLogDays(), 30);

    {
        Settings settings;
        settings.setAccessLogDays(60);
        ASSERT_TRUE(settings.sync());
    }

    EXPECT_EQ(Settings::instance().accessLogDays(), 30);

    Settings::load();
    EXPECT_EQ(Settings::instance().accessLogDays(), 60);
}

//--------------------------------------------------------------------------------------------------
// --create-config writes the section with an empty server, so the emails stay off until an
// administrator fills it in.
TEST_F(RouterSettingsTest, ResetWritesTheSmtpDefaults)
{
    {
        Settings settings;
        settings.reset();
        ASSERT_TRUE(settings.sync());
    }

    Settings settings;
    EXPECT_TRUE(settings.smtpServer().isEmpty());
    EXPECT_EQ(settings.smtpPort(), 587);
    EXPECT_EQ(settings.smtpSecurity(), Settings::SmtpSecurity::STARTTLS);

    QFile file(file_path_);
    ASSERT_TRUE(file.open(QFile::ReadOnly));
    EXPECT_TRUE(file.readAll().contains("[smtp]"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, SmtpSecurityReadBack)
{
    const struct { const char* value; Settings::SmtpSecurity security; } kCases[] = {
        { "none", Settings::SmtpSecurity::NONE },
        { "starttls", Settings::SmtpSecurity::STARTTLS },
        { "tls", Settings::SmtpSecurity::TLS },
        { "ssl", Settings::SmtpSecurity::STARTTLS },
        { "", Settings::SmtpSecurity::STARTTLS }
    };

    for (const auto& test_case : kCases)
    {
        writeConfig(QByteArray("[smtp]\nsecurity=") + test_case.value + "\n");
        EXPECT_EQ(Settings().smtpSecurity(), test_case.security) << test_case.value;
    }
}

//--------------------------------------------------------------------------------------------------
// The seeds of hosts, relays and clients are kept apart, in the sections of their own.
TEST_F(RouterSettingsTest, MlkemSeedsReadBack)
{
    const SecureByteArray host_seed(QByteArray(64, '\x01'));
    const SecureByteArray relay_seed(QByteArray(64, '\x02'));
    const SecureByteArray client_seed(QByteArray(64, '\x03'));

    {
        Settings settings;
        settings.setHostMlkemSeed(host_seed);
        settings.setRelayMlkemSeed(relay_seed);
        settings.setClientMlkemSeed(client_seed);
        ASSERT_TRUE(settings.sync());
    }

    Settings settings;
    EXPECT_TRUE(settings.hostMlkemSeed() == host_seed);
    EXPECT_TRUE(settings.relayMlkemSeed() == relay_seed);
    EXPECT_TRUE(settings.clientMlkemSeed() == client_seed);
}

//--------------------------------------------------------------------------------------------------
// A host key that does not read is not a missing one.
TEST_F(RouterSettingsTest, DamagedHostPrivateKeyIsNotMissing)
{
    writeConfig(QByteArray("[host]\nprivate_key=\n"));
    EXPECT_FALSE(Settings().hostPrivateKey().has_value());

    writeConfig(QByteArray("[host]\nprivate_key=0123456789abcdeg\n"));

    const std::optional<SecureByteArray> private_key = Settings().hostPrivateKey();
    ASSERT_TRUE(private_key.has_value());
    EXPECT_TRUE(private_key->isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, EmptyUpdateAddressIsTheOfficialServer)
{
    EXPECT_EQ(Settings().updateAddress(), "https://aspia.org/updates");

    writeConfig("[update]\naddress=\n");
    EXPECT_EQ(Settings().updateAddress(), "https://aspia.org/updates");
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateAddressLosesTrailingSlashes)
{
    writeConfig("[update]\naddress=https://example.org/mirror//\n");
    EXPECT_EQ(Settings().updateAddress(), "https://example.org/mirror");
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateChannelDefaultsToStable)
{
    EXPECT_EQ(Settings().updateChannel(), "stable");
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UpdateChannelReadBack)
{
    writeConfig("[update]\nchannel=beta\n");
    EXPECT_EQ(Settings().updateChannel(), "beta");
}

//--------------------------------------------------------------------------------------------------
// An empty channel means the default one, as on the client and the host.
TEST_F(RouterSettingsTest, EmptyUpdateChannelIsStable)
{
    writeConfig("[update]\nchannel=\n");
    EXPECT_EQ(Settings().updateChannel(), "stable");
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterSettingsTest, UnknownUpdateChannelIsStable)
{
    writeConfig("[update]\nchannel=betta\n");
    EXPECT_EQ(Settings().updateChannel(), "stable");
}
