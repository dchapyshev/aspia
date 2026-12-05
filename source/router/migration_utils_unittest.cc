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

#include "router/migration_utils.h"

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/secure_byte_array.h"
#include "base/crypto/x25519_key_pair.h"
#include "base/files/file_util.h"
#include "router/settings.h"

class RouterMigrationTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(temp_dir_.isValid());
        qputenv("ASPIA_ROUTER_CONFIG_FILE", (temp_dir_.path() + "/router.conf").toLocal8Bit());
    }

    void TearDown() override
    {
        qunsetenv("ASPIA_ROUTER_CONFIG_FILE");
    }

    // A configuration the way a router before 3.7.0 writes it.
    void writeLegacyConfig()
    {
        {
            Settings settings;
            settings.reset();
            settings.setHostPrivateKey(X25519KeyPair::create().privateKey());
            ASSERT_TRUE(settings.sync());
        }

        IniFile ini(filePath("router.conf"));
        ini.removeValue("host", "mlkem_seed");
        ini.removeValue("relay", "mlkem_seed");
        ini.removeValue("client", "mlkem_seed");
        ini.setBinaryValue(
            "relay", "private_key", X25519KeyPair::create().privateKey().toByteArray());
        ASSERT_TRUE(ini.sync());
    }

    QString filePath(const char* name) const
    {
        return temp_dir_.path() + "/" + name;
    }

    // The public key the file holds must belong to the pair derived from |seed|.
    void expectPublicKeyFile(const char* name, const SecureByteArray& seed) const
    {
        QByteArray content;
        ASSERT_TRUE(readFile(filePath(name), &content));

        MlkemKeyPair key_pair = MlkemKeyPair::fromSeed(seed);
        ASSERT_TRUE(key_pair.isValid());
        EXPECT_EQ(content, key_pair.publicKey().toHex());
    }

    QTemporaryDir temp_dir_;
};

//--------------------------------------------------------------------------------------------------
// Without a configuration there is nothing to migrate: --create-config makes a new one.
TEST_F(RouterMigrationTest, NoMigrationWithoutConfiguration)
{
    EXPECT_FALSE(isMigrationNeeded());
}

//--------------------------------------------------------------------------------------------------
// A router before 3.7.0 gets the ML-KEM keys and keeps its X25519 key for the old hosts.
TEST_F(RouterMigrationTest, LegacyConfigurationGetsMlkemKeys)
{
    writeLegacyConfig();

    const std::optional<SecureByteArray> host_private_key = Settings().hostPrivateKey();
    ASSERT_TRUE(host_private_key.has_value());

    const QByteArray relay_private_key =
        IniFile(filePath("router.conf")).binaryValue("relay", "private_key");
    ASSERT_FALSE(relay_private_key.isEmpty());

    ASSERT_TRUE(isMigrationNeeded());
    ASSERT_TRUE(doMigration());
    EXPECT_FALSE(isMigrationNeeded());

    Settings settings;

    const SecureByteArray host_seed = settings.hostMlkemSeed().value_or(SecureByteArray());
    const SecureByteArray relay_seed = settings.relayMlkemSeed().value_or(SecureByteArray());
    const SecureByteArray client_seed = settings.clientMlkemSeed().value_or(SecureByteArray());

    EXPECT_EQ(host_seed.size(), 64);
    EXPECT_EQ(relay_seed.size(), 64);
    EXPECT_EQ(client_seed.size(), 64);
    EXPECT_FALSE(host_seed == relay_seed);
    EXPECT_FALSE(client_seed == host_seed);
    EXPECT_FALSE(client_seed == relay_seed);

    EXPECT_TRUE(settings.hostPrivateKey() == host_private_key);
    EXPECT_EQ(
        IniFile(filePath("router.conf")).binaryValue("relay", "private_key"), relay_private_key);

    expectPublicKeyFile("host_mlkem.pub", host_seed);
    expectPublicKeyFile("relay_mlkem.pub", relay_seed);
}

//--------------------------------------------------------------------------------------------------
// A key pair the configuration already has is neither replaced nor written out again.
TEST_F(RouterMigrationTest, ExistingMlkemKeyIsKept)
{
    writeLegacyConfig();

    const SecureByteArray host_seed = MlkemKeyPair::create().seed();
    ASSERT_FALSE(host_seed.isEmpty());

    {
        Settings settings;
        settings.setHostMlkemSeed(host_seed);
        ASSERT_TRUE(settings.sync());
    }

    ASSERT_TRUE(isMigrationNeeded());
    ASSERT_TRUE(doMigration());

    Settings settings;
    EXPECT_TRUE(settings.hostMlkemSeed() == host_seed);

    const SecureByteArray relay_seed = settings.relayMlkemSeed().value_or(SecureByteArray());
    EXPECT_EQ(relay_seed.size(), 64);

    EXPECT_FALSE(QFileInfo::exists(filePath("host_mlkem.pub")));
    expectPublicKeyFile("relay_mlkem.pub", relay_seed);
}

//--------------------------------------------------------------------------------------------------
// A router that already has the keys of hosts and relays gets the one of clients alone, and no file.
TEST_F(RouterMigrationTest, ClientMlkemKeyIsAdded)
{
    writeLegacyConfig();

    const SecureByteArray host_seed = MlkemKeyPair::create().seed();
    const SecureByteArray relay_seed = MlkemKeyPair::create().seed();
    ASSERT_FALSE(host_seed.isEmpty());
    ASSERT_FALSE(relay_seed.isEmpty());

    {
        Settings settings;
        settings.setHostMlkemSeed(host_seed);
        settings.setRelayMlkemSeed(relay_seed);
        ASSERT_TRUE(settings.sync());
    }

    ASSERT_TRUE(isMigrationNeeded());
    ASSERT_TRUE(doMigration());
    EXPECT_FALSE(isMigrationNeeded());

    Settings settings;
    EXPECT_TRUE(settings.hostMlkemSeed() == host_seed);
    EXPECT_TRUE(settings.relayMlkemSeed() == relay_seed);

    const SecureByteArray client_seed = settings.clientMlkemSeed().value_or(SecureByteArray());
    EXPECT_TRUE(MlkemKeyPair::fromSeed(client_seed).isValid());

    EXPECT_EQ(QDir(temp_dir_.path()).entryList(QDir::Files), QStringList({ "router.conf" }));
}

//--------------------------------------------------------------------------------------------------
// A seed that does not read is not a missing one. The hosts hold the key of its pair, so it is left
// for the owner to repair.
TEST_F(RouterMigrationTest, DamagedSeedIsKept)
{
    static const char kDamagedSeed[] = "0123456789abcde";

    writeLegacyConfig();

    {
        IniFile ini(filePath("router.conf"));
        ini.setStringValue("host", "mlkem_seed", kDamagedSeed);
        ASSERT_TRUE(ini.sync());
    }

    ASSERT_TRUE(isMigrationNeeded());
    ASSERT_TRUE(doMigration());
    EXPECT_FALSE(isMigrationNeeded());

    EXPECT_EQ(IniFile(filePath("router.conf")).stringValue("host", "mlkem_seed"), kDamagedSeed);
    EXPECT_FALSE(QFileInfo::exists(filePath("host_mlkem.pub")));

    Settings settings;
    ASSERT_TRUE(settings.hostMlkemSeed().has_value());
    EXPECT_TRUE(settings.hostMlkemSeed()->isEmpty());

    const SecureByteArray relay_seed = settings.relayMlkemSeed().value_or(SecureByteArray());
    expectPublicKeyFile("relay_mlkem.pub", relay_seed);
}

//--------------------------------------------------------------------------------------------------
// A public key that cannot be written fails the migration and leaves the configuration without the
// pair, so the next start tries again.
TEST_F(RouterMigrationTest, UnwritablePublicKeyKeepsTheConfiguration)
{
    writeLegacyConfig();

    // A directory in place of the file makes the write fail.
    ASSERT_TRUE(QDir().mkdir(filePath("host_mlkem.pub")));

    EXPECT_FALSE(doMigration());
    EXPECT_TRUE(isMigrationNeeded());

    Settings settings;
    EXPECT_FALSE(settings.hostMlkemSeed().has_value());
    EXPECT_FALSE(settings.relayMlkemSeed().has_value());
    EXPECT_FALSE(settings.clientMlkemSeed().has_value());
}

//--------------------------------------------------------------------------------------------------
// A migration that fails halfway takes back the public key it has already written, because the
// seed of that key is not saved.
TEST_F(RouterMigrationTest, FailedMigrationLeavesNoPublicKey)
{
    writeLegacyConfig();

    ASSERT_TRUE(QDir().mkdir(filePath("relay_mlkem.pub")));

    EXPECT_FALSE(doMigration());
    EXPECT_FALSE(QFileInfo::exists(filePath("host_mlkem.pub")));
    EXPECT_TRUE(isMigrationNeeded());
}

//--------------------------------------------------------------------------------------------------
// The configuration is written last. When that fails, both public keys are taken back.
TEST_F(RouterMigrationTest, UnwrittenConfigurationLeavesNoPublicKeys)
{
    // A configuration that does not read as a whole is never written back.
    ASSERT_TRUE(writeFile(filePath("router.conf"), QByteArray("[host]\nport\n")));

    EXPECT_FALSE(doMigration());
    EXPECT_FALSE(QFileInfo::exists(filePath("host_mlkem.pub")));
    EXPECT_FALSE(QFileInfo::exists(filePath("relay_mlkem.pub")));
}
