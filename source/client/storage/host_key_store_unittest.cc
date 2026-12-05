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


#include "client/storage/host_key_store.h"

#include "client/storage/database_test_base.h"

namespace {

const QByteArray kKey(1568, 'k');
const QByteArray kAnotherKey(1568, 'a');

} // namespace

class HostKeyStoreTest : public DatabaseTestBase
{
protected:
    HostConfig localHost(qint64 entry_id)
    {
        LocalHostConfig host;
        EXPECT_EQ(local_hosts_.find(entry_id, &host), Database::FindResult::FOUND);
        return HostConfig::forLocalHost(host);
    }

    static RouterConfig router(const QByteArray& mlkem_public_key)
    {
        RouterConfig router;
        router.setAddress("router.example.com");
        router.setUsername("router-user");
        router.setPassword(SecureString("router-secret"));
        router.setMlkemPublicKey(mlkem_public_key);
        return router;
    }

    HostKeyStore host_keys_{ db_ };
};

//--------------------------------------------------------------------------------------------------
TEST_F(HostKeyStoreTest, LocalHostKeyBelongsToItsEntry)
{
    const qint64 first = addHost("first", 0);
    const qint64 second = addHost("second", 0);

    ASSERT_TRUE(host_keys_.save(localHost(first), kKey));
    EXPECT_EQ(host_keys_.find(localHost(first)), kKey);
    EXPECT_TRUE(host_keys_.find(localHost(second)).isEmpty());

    ASSERT_TRUE(host_keys_.save(localHost(first), kAnotherKey));
    EXPECT_EQ(host_keys_.find(localHost(first)), kAnotherKey);

    ASSERT_TRUE(host_keys_.remove(localHost(first)));
    EXPECT_TRUE(host_keys_.find(localHost(first)).isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostKeyStoreTest, KeyOfARemovedHostIsGone)
{
    const qint64 unsynced = addHost("unsynced", 0);
    const qint64 synced = addHost("synced", 0);
    ASSERT_TRUE(markSynced("local_hosts", synced, 1));

    const HostConfig unsynced_host = localHost(unsynced);
    const HostConfig synced_host = localHost(synced);

    ASSERT_TRUE(host_keys_.save(unsynced_host, kKey));
    ASSERT_TRUE(host_keys_.save(synced_host, kKey));

    ASSERT_TRUE(local_hosts_.remove(unsynced));
    ASSERT_TRUE(local_hosts_.remove(synced));

    EXPECT_TRUE(host_keys_.find(unsynced_host).isEmpty());
    EXPECT_TRUE(host_keys_.find(synced_host).isEmpty());
    EXPECT_FALSE(host_keys_.save(synced_host, kKey));
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostKeyStoreTest, RouterHostKeyBelongsToItsId)
{
    const HostConfig host = HostConfig::forRouterHost(100500, "host");
    const HostConfig another = HostConfig::forRouterHost(100501, "another");

    ASSERT_TRUE(host_keys_.save(host, kKey));
    EXPECT_EQ(host_keys_.find(host), kKey);
    EXPECT_TRUE(host_keys_.find(another).isEmpty());

    ASSERT_TRUE(host_keys_.remove(host));
    EXPECT_TRUE(host_keys_.find(host).isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostKeyStoreTest, HostsWithoutARecordKeepNoKey)
{
    const HostConfig temporary = HostConfig::forRouterHost(900000001, "temporary");

    HostConfig by_address;
    by_address.setAddress("192.168.0.1");

    for (const HostConfig& host : { temporary, by_address })
    {
        EXPECT_TRUE(host_keys_.save(host, kKey));
        EXPECT_TRUE(host_keys_.find(host).isEmpty());
    }
}

//--------------------------------------------------------------------------------------------------
// Another key means another router, or one installed anew, where the same ids name other hosts.
TEST_F(HostKeyStoreTest, RouterHostKeysGoWithTheKeyOfTheRouter)
{
    RouterConfig config = router(kKey);
    ASSERT_TRUE(router_store_.save(config));

    const HostConfig host = HostConfig::forRouterHost(100500, "host");
    const qint64 local = addHost("local", 0);

    ASSERT_TRUE(host_keys_.save(host, kKey));
    ASSERT_TRUE(host_keys_.save(localHost(local), kKey));

    config.setUsername("another-user");
    ASSERT_TRUE(router_store_.save(config));
    EXPECT_EQ(host_keys_.find(host), kKey);

    config.setMlkemPublicKey(kAnotherKey);
    ASSERT_TRUE(router_store_.save(config));
    EXPECT_TRUE(host_keys_.find(host).isEmpty());
    EXPECT_EQ(host_keys_.find(localHost(local)), kKey);

    ASSERT_TRUE(host_keys_.save(host, kKey));

    config.setMlkemPublicKey(QByteArray());
    ASSERT_TRUE(router_store_.save(config));
    EXPECT_TRUE(host_keys_.find(host).isEmpty());
}

//--------------------------------------------------------------------------------------------------
// The first key of the router comes after a login, when the keys of its hosts are already its own.
TEST_F(HostKeyStoreTest, FirstKeyOfTheRouterKeepsTheKeysOfItsHosts)
{
    RouterConfig config = router(QByteArray());
    ASSERT_TRUE(router_store_.save(config));

    const HostConfig host = HostConfig::forRouterHost(100500, "host");
    ASSERT_TRUE(host_keys_.save(host, kKey));

    config.setMlkemPublicKey(kKey);
    ASSERT_TRUE(router_store_.save(config));
    EXPECT_EQ(host_keys_.find(host), kKey);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostKeyStoreTest, RouterRecordThatDoesNotOpenTakesTheKeysOfItsHosts)
{
    ASSERT_TRUE(router_store_.save(router(kKey)));

    const HostConfig host = HostConfig::forRouterHost(100500, "host");
    ASSERT_TRUE(host_keys_.save(host, kKey));

    {
        SqlDatabase raw;
        ASSERT_TRUE(raw.open(file_path_));
        ASSERT_TRUE(raw.exec("UPDATE settings SET value='AA==' WHERE name='router'"));
    }

    ASSERT_TRUE(router_store_.save(router(QByteArray())));
    EXPECT_TRUE(host_keys_.find(host).isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostKeyStoreTest, ImportForgetsTheKeysOfRouterHosts)
{
    ASSERT_TRUE(router_store_.save(router(kKey)));

    const HostConfig host = HostConfig::forRouterHost(100500, "host");
    ASSERT_TRUE(host_keys_.save(host, kKey));

    ASSERT_TRUE(db_.import(router(kKey), {}, {}, {}, {}, {}));
    EXPECT_TRUE(host_keys_.find(host).isEmpty());
}
