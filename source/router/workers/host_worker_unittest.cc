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

#include "router/workers/host_worker.h"

#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <asio/ip/tcp.hpp>
#include <asio/read.hpp>
#include <asio/write.hpp>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "base/serialization.h"
#include "base/crypto/generic_hash.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/x25519_key_pair.h"
#include "base/net/tcp_channel_native.h"
#include "base/peer/client_authenticator.h"
#include "base/sql/sql_database.h"
#include "base/sql/sql_query.h"
#include "proto/key_exchange.h"
#include "proto/router.h"
#include "proto/router_constants.h"
#include "proto/router_host.h"
#include "router/router_test_worker.h"
#include "router/settings.h"
#include "router/shared_hosts.h"
#include "router/storage/host_store.h"

namespace {

// The waits exist to fail a broken test instead of hanging forever, not to measure anything.
const Seconds kWaitTimeout{ 30 };

const char kHostKey[] = "the-key-the-host-presents";
const char kHardwareId[] = "hw-id-of-the-host";

// How long a connection that has not asked for an id is kept.
constexpr Seconds kIdentifyTimeout{ 30 };

// How many id requests one connection may make.
constexpr int kMaxIdRequests = 5;

//--------------------------------------------------------------------------------------------------
// A free loopback port for the listener of the worker. The port is released before the worker
// starts, and the worker binds with reuse_address, so the window between the two is harmless.
quint16 pickFreePort()
{
    asio::io_context io_context;
    asio::ip::tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), 0);

    std::error_code error_code;
    asio::ip::tcp::acceptor acceptor(io_context);
    acceptor.open(endpoint.protocol(), error_code);
    CHECK(!error_code);
    acceptor.bind(endpoint, error_code);
    CHECK(!error_code);

    return acceptor.local_endpoint().port();
}

} // namespace

// Fires the timer of the worker with a synthetic clock, in the thread of the worker. In production
// the timer runs with the real time, and the tests cannot wait the real timeouts out.
class HostWorkerTestPeer
{
public:
    explicit HostWorkerTestPeer(HostWorker* worker)
        : worker_(worker)
    {
        // Nothing
    }

    void fireTimer(TimePoint now)
    {
        std::mutex lock;
        std::condition_variable finished;
        bool done = false;

        worker_->post([&]()
        {
            worker_->onTimer(now);

            std::lock_guard guard(lock);
            done = true;
            finished.notify_one();
        });

        std::unique_lock guard(lock);
        finished.wait(guard, [&]() { return done; });
    }

    std::string_view approveHost(HostId host_id)
    {
        std::mutex lock;
        std::condition_variable finished;
        bool done = false;
        std::string_view result;

        worker_->post([&]()
        {
            result = worker_->doApproveHost(host_id);

            std::lock_guard guard(lock);
            done = true;
            finished.notify_one();
        });

        std::unique_lock guard(lock);
        finished.wait(guard, [&]() { return done; });
        return result;
    }

    std::string_view removeHost(HostId host_id)
    {
        std::mutex lock;
        std::condition_variable finished;
        bool done = false;
        std::string_view result;

        worker_->post([&]()
        {
            result = worker_->doRemoveHost(host_id).error_code;

            std::lock_guard guard(lock);
            done = true;
            finished.notify_one();
        });

        std::unique_lock guard(lock);
        finished.wait(guard, [&]() { return done; });
        return result;
    }

private:
    HostWorker* worker_;
};

// The host channel of the router end to end. A real HostWorker listens on the loopback interface
// with the anonymous access it grants hosts, and the peer of the test connects and asks for its id
// exactly the way a host does.
class HostWorkerTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(temp_dir_.isValid());

        db_path_ = temp_dir_.path() + "/router.db3";
        qputenv("ASPIA_ROUTER_CONFIG_FILE", (temp_dir_.path() + "/router.conf").toLocal8Bit());
        qputenv("ASPIA_ROUTER_DB_FILE", db_path_.toLocal8Bit());

        SharedHosts::instance().clear();

        router_keys_ = X25519KeyPair::create();
        ASSERT_TRUE(router_keys_.isValid());

        router_mlkem_keys_ = MlkemKeyPair::create();
        ASSERT_TRUE(router_mlkem_keys_.isValid());

        host_router_key_ = router_mlkem_keys_.publicKey();

        host_port_ = pickFreePort();

        Settings settings;
        if (x25519_key_ == X25519Key::VALID)
            settings.setHostPrivateKey(SecureByteArray(router_keys_.privateKey()));
        else if (x25519_key_ == X25519Key::ABSENT)
            settings.reset();
        settings.setHostMlkemSeed(router_mlkem_keys_.seed());
        settings.setHostListenInterface("127.0.0.1");
        settings.setHostPort(host_port_);
        settings.sync();

        if (x25519_key_ == X25519Key::DAMAGED)
        {
            IniFile ini(temp_dir_.path() + "/router.conf");
            ini.setStringValue("host", "private_key", "0123456789abcdeg");
            ASSERT_TRUE(ini.sync());
        }

        Settings::load();

        // The host is already approved, so it presents its key and gets its permanent id.
        ASSERT_TRUE(database_.open(db_path_));

        HostStore store(database_);
        ASSERT_TRUE(store.add(keyHash(kHostKey), kHardwareId));
        ASSERT_EQ(store.findByKey(keyHash(kHostKey), &host_id_), proto::router::kErrorOk);

        // The record says the host is connected, the way a router that was killed leaves it.
        ASSERT_TRUE(raw_database_.open(db_path_));
        ASSERT_TRUE(store.updateInfo(host_id_, kHardwareId, "computer", "x86_64", "3.6.0", "Windows 11", "127.0.0.1"));
        ASSERT_TRUE(isMarkedOnline());

        std::unique_ptr<RouterTestWorker> peer_worker = std::make_unique<RouterTestWorker>(db_path_);
        peer_worker_ = peer_worker.get();
        workers_.add(std::move(peer_worker));

        std::unique_ptr<HostWorker> host_worker = std::make_unique<HostWorker>();
        host_worker_ = host_worker.get();
        workers_.add(std::move(host_worker));

        workers_.start();
    }

    void TearDown() override
    {
        for (const std::unique_ptr<Peer>& peer : peers_)
            closePeer(peer.get());
        peers_.clear();

        SharedHosts::instance().clear();
        qunsetenv("ASPIA_ROUTER_CONFIG_FILE");
        qunsetenv("ASPIA_ROUTER_DB_FILE");
    }

    // What the configuration holds as the X25519 key of the router.
    enum class X25519Key { VALID, ABSENT, DAMAGED };

    // One connected peer of the test and what the router did to it.
    struct Peer
    {
        TcpChannel* channel = nullptr;
        std::atomic<HostId> assigned_host_id { kInvalidHostId };
        std::atomic<bool> authenticated { false };
        std::atomic<bool> disconnected { false };
        std::atomic<bool> remove_command_received { false };

        // Written by the thread of the peer before the flag is raised.
        std::string update_params;
        std::atomic<bool> update_command_received { false };
    };

    // What the router stores for a host is the hash of the key the host presents.
    static QByteArray keyHash(std::string_view key)
    {
        return GenericHash::hash(GenericHash::Type::BLAKE2b512, key);
    }

    // Connects a peer that behaves like a host: anonymous authentication as a host, then
    // one request for its existing id. Returns once the router has answered. A peer that does not
    // ask stays silent after the authentication, and the call returns as soon as it is in.
    [[nodiscard]] Peer* connectHost(bool ask_for_id = true)
    {
        peers_.push_back(std::make_unique<Peer>());
        Peer* peer = peers_.back().get();

        peer_worker_->invoke([this, peer, ask_for_id]()
        {
            ClientAuthenticator* authenticator = new ClientAuthenticator();
            authenticator->setIdentify(host_identify_);
            authenticator->setPeerPublicKey(host_router_key_);
            authenticator->setSessionType(proto::router::SESSION_TYPE_HOST);

            peer->channel = new TcpChannelNative(TcpChannel::Type::DIRECT, authenticator, nullptr);

            QObject::connect(peer_worker_, &Worker::sig_tick, peer->channel, &TcpChannel::tick);

            QObject::connect(peer->channel, &TcpChannel::sig_errorOccurred, peer->channel,
                             [peer](TcpChannel::ErrorCode /* error_code */)
            {
                peer->disconnected = true;
            });

            QObject::connect(peer->channel, &TcpChannel::sig_authenticated, peer->channel,
                             [peer, ask_for_id]()
            {
                peer->channel->setPaused(false);
                peer->authenticated = true;

                if (!ask_for_id)
                    return;

                proto::router::HostToRouter message;
                proto::router::HostIdRequest* request = message.mutable_host_id_request();
                request->set_type(proto::router::HostIdRequest::EXISTING_ID);
                request->set_key(kHostKey);
                request->set_hw_id(kHardwareId);

                peer->channel->send(0, serialize(message));
            });

            QObject::connect(peer->channel, &TcpChannel::sig_messageReceived, peer->channel,
                             [peer](quint8 /* channel_id */, const QByteArray& buffer)
            {
                proto::router::RouterToHost message;
                if (!parse(buffer, &message))
                    return;

                if (message.has_host_id_response())
                {
                    peer->assigned_host_id = message.host_id_response().host_id();
                }
                else if (message.host_command().command_name() == proto::router::kCommandHostUpdate)
                {
                    peer->update_params = message.host_command().params();
                    peer->update_command_received = true;
                }
            });

            peer->channel->connectTo("127.0.0.1", host_port_);
        });

        const bool ready = ask_for_id
            ? waitFor([&]() { return peer->assigned_host_id.load() == host_id_ || peer->disconnected.load(); })
            : waitFor([&]() { return peer->authenticated.load() || peer->disconnected.load(); });

        return ready && !peer->disconnected.load() ? peer : nullptr;
    }

    // Connects a peer that behaves like a brand new host: anonymous authentication, then a request
    // for a new id. The router answers with a temporary id and keeps the connection among the
    // temporary hosts until an administrator approves it.
    [[nodiscard]] Peer* connectTempHost(bool portable = false)
    {
        peers_.push_back(std::make_unique<Peer>());
        Peer* peer = peers_.back().get();

        peer_worker_->invoke([this, peer, portable]()
        {
            ClientAuthenticator* authenticator = new ClientAuthenticator();
            authenticator->setIdentify(host_identify_);
            authenticator->setPeerPublicKey(host_router_key_);
            authenticator->setSessionType(proto::router::SESSION_TYPE_HOST);

            peer->channel = new TcpChannelNative(TcpChannel::Type::DIRECT, authenticator, nullptr);

            QObject::connect(peer_worker_, &Worker::sig_tick, peer->channel, &TcpChannel::tick);

            QObject::connect(peer->channel, &TcpChannel::sig_errorOccurred, peer->channel,
                             [peer](TcpChannel::ErrorCode /* error_code */)
            {
                peer->disconnected = true;
            });

            QObject::connect(peer->channel, &TcpChannel::sig_authenticated, peer->channel,
                             [peer, portable]()
            {
                peer->channel->setPaused(false);
                peer->authenticated = true;

                proto::router::HostToRouter message;
                proto::router::HostIdRequest* request = message.mutable_host_id_request();
                request->set_type(proto::router::HostIdRequest::NEW_ID);
                request->set_hw_id(kHardwareId);
                request->set_portable(portable);

                peer->channel->send(0, serialize(message));
            });

            QObject::connect(peer->channel, &TcpChannel::sig_messageReceived, peer->channel,
                             [peer](quint8 /* channel_id */, const QByteArray& buffer)
            {
                proto::router::RouterToHost message;
                if (!parse(buffer, &message))
                    return;

                if (message.has_host_id_response())
                    peer->assigned_host_id = message.host_id_response().host_id();
                else if (message.host_command().command_name() == proto::router::kCommandHostRemove)
                    peer->remove_command_received = true;
            });

            peer->channel->connectTo("127.0.0.1", host_port_);
        });

        const bool ready =
            waitFor([peer]() { return isTempHostId(peer->assigned_host_id.load()); });

        return ready ? peer : nullptr;
    }

    // Asks the worker for a page of the temporary host list from another worker thread, the way
    // an operator does. |portable| picks the Quick Support hosts instead of the unapproved ones.
    proto::router::TempHostList tempHostList(qint64 offset, qint64 count, bool portable = false)
    {
        proto::router::TempHostList list;
        std::atomic<bool> done { false };

        peer_worker_->invoke([&]()
        {
            host_worker_->requestTempHostList(portable, offset, count, peer_worker_,
                                              [&](proto::router::TempHostList&& result)
            {
                list = std::move(result);
                done = true;
            });
        });

        EXPECT_TRUE(waitFor([&]() { return done.load(); }));
        return list;
    }

    // The peer goes away the way a host whose connection was lost does. The channel belongs to the
    // thread of the peer worker, and so does its teardown.
    void closePeer(Peer* peer)
    {
        peer_worker_->invoke([peer]()
        {
            delete peer->channel;
            peer->channel = nullptr;
        });
    }

    // One more request for an existing id, the way a host that was told "not found" would repeat.
    void sendIdRequest(Peer* peer, const char* key)
    {
        peer_worker_->invoke([peer, key]()
        {
            proto::router::HostToRouter message;
            proto::router::HostIdRequest* request = message.mutable_host_id_request();
            request->set_type(proto::router::HostIdRequest::EXISTING_ID);
            request->set_key(key);
            request->set_hw_id(kHardwareId);

            peer->channel->send(0, serialize(message));
        });
    }

    // Disconnects the host the way the administrator console does, from another worker thread.
    [[nodiscard]] bool disconnectHost()
    {
        std::atomic<bool> done { false };
        std::atomic<bool> disconnected { false };

        peer_worker_->invoke([&]()
        {
            host_worker_->disconnectHost(host_id_, peer_worker_, [&](bool result)
            {
                disconnected = result;
                done = true;
            });
        });

        return waitFor([&]() { return done.load(); }) && disconnected.load();
    }

    // Whether the record of the host says it is connected.
    [[nodiscard]] bool isMarkedOnline()
    {
        SqlQuery query(raw_database_, "SELECT online FROM hosts WHERE id=?");
        query.addUInt64(host_id_);

        return query.next() == SqlQuery::StepResult::ROW && query.columnInt64(0) != 0;
    }

    // Asks for the update of the host the way the update worker does, through the queue of the worker.
    void updateHost(const QByteArray& params)
    {
        host_worker_->post([this, params]() { host_worker_->onUpdateHost(host_id_, params); });
    }

    // Removes the host the way the administrator console does, from another worker thread.
    void removeHost()
    {
        peer_worker_->invoke([this]()
        {
            host_worker_->removeHost(host_id_, peer_worker_,
                                     [](HostWorker::RemoveHostResult&& /* result */) {});
        });
    }

    // Fires the timer with the synthetic |now| until the router drops the peer. The polling covers
    // the gap between the authentication of the peer and the moment the worker picks it up.
    [[nodiscard]] bool firedUntilDisconnected(Peer* peer, TimePoint now)
    {
        HostWorkerTestPeer timer(host_worker_);

        const TimePoint give_up = Clock::now() + kWaitTimeout;
        while (Clock::now() < give_up)
        {
            timer.fireTimer(now);
            if (peer->disconnected.load())
                return true;

            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        return false;
    }

    // Polls |condition| until it holds. The wait bounds a broken test, the condition is what the
    // test is actually about.
    [[nodiscard]] static bool waitFor(const std::function<bool()>& condition,
                                      Seconds timeout = kWaitTimeout)
    {
        const TimePoint give_up = Clock::now() + timeout;
        while (Clock::now() < give_up)
        {
            if (condition())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        return false;
    }

    QTemporaryDir temp_dir_;
    QString db_path_;
    Database database_;
    SqlDatabase raw_database_;

    X25519KeyPair router_keys_;
    MlkemKeyPair router_mlkem_keys_;
    X25519Key x25519_key_ = X25519Key::VALID;

    proto::key_exchange::Identify host_identify_ = proto::key_exchange::IDENTIFY_ANONYMOUS_V1;
    QByteArray host_router_key_;
    quint16 host_port_ = 0;
    HostId host_id_ = kInvalidHostId;

    WorkerManager workers_;
    RouterTestWorker* peer_worker_ = nullptr;
    HostWorker* host_worker_ = nullptr;
    std::vector<std::unique_ptr<Peer>> peers_;
};

// The router of a new installation: --create-config starts from the defaults, which leave the
// X25519 key empty, and gives it the ML-KEM pair only.
class HostWorkerWithoutX25519KeyTest : public HostWorkerTest
{
protected:
    HostWorkerWithoutX25519KeyTest()
    {
        x25519_key_ = X25519Key::ABSENT;
    }
};

// A router whose X25519 key in the configuration does not read.
class HostWorkerWithDamagedX25519KeyTest : public HostWorkerTest
{
protected:
    HostWorkerWithDamagedX25519KeyTest()
    {
        x25519_key_ = X25519Key::DAMAGED;
    }
};

//--------------------------------------------------------------------------------------------------
// A connected host is announced as reachable, which is what makes a connection offer to it possible.
TEST_F(HostWorkerTest, ConnectedHostIsAnnounced)
{
    ASSERT_TRUE(connectHost());
    EXPECT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));
}

//--------------------------------------------------------------------------------------------------
// A host that has not received the ML-KEM key of the router yet still connects with the X25519 one.
TEST_F(HostWorkerTest, HostWithTheX25519KeyIsAnnounced)
{
    host_identify_ = proto::key_exchange::IDENTIFY_ANONYMOUS_V0;
    host_router_key_ = router_keys_.publicKey();

    ASSERT_TRUE(connectHost());
    EXPECT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));
}

//--------------------------------------------------------------------------------------------------
// A host that holds an ML-KEM key of another router cannot finish the handshake.
TEST_F(HostWorkerTest, HostWithAnotherMlkemKeyIsRefused)
{
    host_router_key_ = MlkemKeyPair::create().publicKey();

    EXPECT_FALSE(connectHost(false));
    EXPECT_FALSE(peers_.back()->authenticated.load());
    EXPECT_TRUE(peers_.back()->disconnected.load());

    // The same listener takes a host that holds the key of this router.
    host_router_key_ = router_mlkem_keys_.publicKey();
    EXPECT_TRUE(connectHost());
}

//--------------------------------------------------------------------------------------------------
// A host before 3.7.0 offers the handshake without ML-KEM, and the router answers it in kind.
TEST_F(HostWorkerTest, LegacyClientHelloIsAnswered)
{
    X25519KeyPair host_keys = X25519KeyPair::create();
    ASSERT_TRUE(host_keys.isValid());

    proto::key_exchange::ClientHello client_hello;
    client_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    client_hello.set_identify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_hello.set_x25519_public_key(host_keys.publicKey().toStdString());
    client_hello.set_iv(std::string(12, '\x01'));

    const QByteArray message = serialize(client_hello);
    const quint32 message_size = static_cast<quint32>(message.size());

    // A handshake frame: the type in the first byte of the header, the size in its last four.
    QByteArray request(8, '\0');
    request[0] = 2;
    memcpy(request.data() + 4, &message_size, sizeof(message_size));
    request += message;

    const asio::ip::tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), host_port_);

    asio::io_context io_context;
    asio::ip::tcp::socket socket(io_context);
    std::error_code error_code;

    socket.connect(endpoint, error_code);
    ASSERT_FALSE(error_code);

    asio::write(
        socket, asio::buffer(request.constData(), static_cast<size_t>(request.size())), error_code);
    ASSERT_FALSE(error_code);

    QByteArray header(8, '\0');
    asio::read(socket, asio::buffer(header.data(), static_cast<size_t>(header.size())), error_code);
    ASSERT_FALSE(error_code);

    quint32 reply_size = 0;
    memcpy(&reply_size, header.constData() + 4, sizeof(reply_size));
    ASSERT_LE(reply_size, 16u * 1024u);

    QByteArray reply(static_cast<qsizetype>(reply_size), '\0');
    asio::read(socket, asio::buffer(reply.data(), static_cast<size_t>(reply.size())), error_code);
    ASSERT_FALSE(error_code);

    proto::key_exchange::ServerHello server_hello;
    ASSERT_TRUE(parse(reply, &server_hello));
    EXPECT_EQ(server_hello.handshake_version(), proto::key_exchange::HANDSHAKE_VERSION_0);
    EXPECT_TRUE(server_hello.mlkem_ciphertext().empty());
}

//--------------------------------------------------------------------------------------------------
// Without the X25519 key the router serves the hosts that hold its ML-KEM key and no others.
TEST_F(HostWorkerWithoutX25519KeyTest, OnlyHostsWithTheMlkemKeyAreAccepted)
{
    ASSERT_TRUE(connectHost());
    EXPECT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));

    host_identify_ = proto::key_exchange::IDENTIFY_ANONYMOUS_V0;
    host_router_key_ = router_keys_.publicKey();

    EXPECT_FALSE(connectHost(false));
    EXPECT_TRUE(peers_.back()->disconnected.load());
}

//--------------------------------------------------------------------------------------------------
// An X25519 key that does not read keeps the router from listening for hosts at all.
TEST_F(HostWorkerWithDamagedX25519KeyTest, HostsAreNotListenedFor)
{
    const asio::ip::tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), host_port_);

    asio::io_context io_context;
    asio::ip::tcp::socket socket(io_context);
    std::error_code error_code;

    socket.connect(endpoint, error_code);
    EXPECT_TRUE(error_code);
}

//--------------------------------------------------------------------------------------------------
// A host that reconnects while its old connection is still around displaces it. The old connection
// goes away and the host stays announced through the new one.
TEST_F(HostWorkerTest, ReconnectedHostDisplacesItsStalePredecessor)
{
    Peer* first = connectHost();
    ASSERT_TRUE(first);
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));

    ASSERT_TRUE(connectHost());

    EXPECT_TRUE(waitFor([first]() { return first->disconnected.load(); }));
    EXPECT_TRUE(SharedHosts::instance().contains(host_id_));

    HostWorkerTestPeer timer(host_worker_);
    timer.fireTimer(Clock::now());
    EXPECT_TRUE(isMarkedOnline());
}

//--------------------------------------------------------------------------------------------------
// The records of a router that was killed say its hosts are still connected.
TEST_F(HostWorkerTest, StartedRouterMarksEveryHostOffline)
{
    EXPECT_TRUE(waitFor([this]() { return !isMarkedOnline(); }));
}

//--------------------------------------------------------------------------------------------------
// A second router started by mistake does not get the port of the first, and the records of the
// hosts the first one serves are not its to reset.
TEST_F(HostWorkerTest, SecondRouterLeavesTheRecordsAlone)
{
    ASSERT_TRUE(connectHost());
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));
    ASSERT_TRUE(isMarkedOnline());

    {
        WorkerManager second_router;
        second_router.add(std::make_unique<HostWorker>());
        second_router.start();
    }

    EXPECT_TRUE(isMarkedOnline());
}

//--------------------------------------------------------------------------------------------------
// A lost connection is not written at once: the hosts that went away are marked offline together,
// on the tick of the worker.
TEST_F(HostWorkerTest, LostHostIsMarkedOfflineOnTheTick)
{
    Peer* peer = connectHost();
    ASSERT_TRUE(peer);
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));
    EXPECT_TRUE(isMarkedOnline());

    closePeer(peer);
    ASSERT_TRUE(waitFor([this]() { return !SharedHosts::instance().contains(host_id_); }));

    HostWorkerTestPeer timer(host_worker_);
    timer.fireTimer(Clock::now());
    EXPECT_FALSE(isMarkedOnline());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostWorkerTest, HostThatCameBackBeforeTheTickStaysMarkedOnline)
{
    Peer* first = connectHost();
    ASSERT_TRUE(first);
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));

    closePeer(first);
    ASSERT_TRUE(waitFor([this]() { return !SharedHosts::instance().contains(host_id_); }));

    ASSERT_TRUE(connectHost());
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));

    HostWorkerTestPeer timer(host_worker_);
    timer.fireTimer(Clock::now());
    EXPECT_TRUE(isMarkedOnline());
}

//--------------------------------------------------------------------------------------------------
// The client that disconnects a host rereads the list as soon as it gets the answer, so the record
// does not wait for the tick.
TEST_F(HostWorkerTest, DisconnectedHostIsMarkedOfflineAtOnce)
{
    ASSERT_TRUE(connectHost());
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));
    ASSERT_TRUE(isMarkedOnline());

    ASSERT_TRUE(disconnectHost());
    EXPECT_FALSE(isMarkedOnline());
}

//--------------------------------------------------------------------------------------------------
// A host can have more than one connection for a while: the router has not noticed that the old
// one is dead yet, and the host has already reconnected. Removing the host must not leave a
// connection behind that puts it back among the reachable ones when the other one goes away.
TEST_F(HostWorkerTest, RemovedHostIsNotAnnouncedByAnotherConnection)
{
    Peer* first = connectHost();
    ASSERT_TRUE(first);
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));

    removeHost();
    ASSERT_TRUE(waitFor([this]() { return !SharedHosts::instance().contains(host_id_); }));

    // The host reconnects, is recognised by the record on its way out and told to remove itself.
    // The stale predecessor is dropped in favour of the new one, the same as for any other host.
    ASSERT_TRUE(connectHost());
    EXPECT_TRUE(waitFor([first]() { return first->disconnected.load(); }));

    EXPECT_FALSE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); },
                         Seconds(2)));
}

//--------------------------------------------------------------------------------------------------
// A host asks for its id as soon as it is authenticated. A connection that never asks serves
// nobody, and anonymous access means anybody can open one, so it is not kept around.
TEST_F(HostWorkerTest, SilentConnectionIsDropped)
{
    Peer* peer = connectHost(false);
    ASSERT_TRUE(peer);

    EXPECT_TRUE(firedUntilDisconnected(peer, Clock::now() + kIdentifyTimeout + Seconds(1)));
}

//--------------------------------------------------------------------------------------------------
// A request that finds nothing does not spend the single attempt a connection has, or a host told
// "not found" could not ask for a new id. What it must not buy is an endless stream of lookups on
// a connection that costs the peer nothing.
TEST_F(HostWorkerTest, TooManyIdRequestsCloseTheConnection)
{
    Peer* peer = connectHost(false);
    ASSERT_TRUE(peer);

    for (int i = 0; i < kMaxIdRequests + 1; ++i)
        sendIdRequest(peer, "the-key-nobody-knows");

    EXPECT_TRUE(waitFor([peer]() { return peer->disconnected.load(); }));
}

//--------------------------------------------------------------------------------------------------
// A removed host stops being reachable at once. Its connection lives on until it carries the remove
// command out, and while it is announced a client that knows the id would be given an offer to a
// host the administrator has already removed.
TEST_F(HostWorkerTest, RemovedHostIsNoLongerAnnounced)
{
    ASSERT_TRUE(connectHost());
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));

    removeHost();

    EXPECT_TRUE(waitFor([this]() { return !SharedHosts::instance().contains(host_id_); }));
}

//--------------------------------------------------------------------------------------------------
// The temporary host list is served page by page in one stable order, with the count of the whole
// list on every page.
TEST_F(HostWorkerTest, TempHostListIsPagedInAStableOrder)
{
    ASSERT_TRUE(connectTempHost());
    ASSERT_TRUE(connectTempHost());
    ASSERT_TRUE(connectTempHost());

    const proto::router::TempHostList first = tempHostList(0, 2);
    ASSERT_EQ(first.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(first.total_count(), 3);
    ASSERT_EQ(first.host_size(), 2);
    EXPECT_LT(first.host(0).temp_id(), first.host(1).temp_id());

    const proto::router::TempHostList second = tempHostList(2, 2);
    ASSERT_EQ(second.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(second.total_count(), 3);
    ASSERT_EQ(second.host_size(), 1);
    EXPECT_LT(first.host(1).temp_id(), second.host(0).temp_id());
}

//--------------------------------------------------------------------------------------------------
// A temporary host is listed with the wall-clock moment it connected. The router counts its
// connections on a monotonic clock, so the moment is derived and may come out a second early.
TEST_F(HostWorkerTest, TempHostIsListedWithItsConnectTime)
{
    const qint64 before = secondsSinceEpoch();
    ASSERT_TRUE(connectTempHost());

    const proto::router::TempHostList list = tempHostList(0, 1);
    const qint64 after = secondsSinceEpoch();

    ASSERT_EQ(list.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(list.host_size(), 1);
    EXPECT_GE(list.host(0).connect_time(), before - 1);
    EXPECT_LE(list.host(0).connect_time(), after);
}

//--------------------------------------------------------------------------------------------------
// A request that names no page has a count of zero and is refused, as is one that asks for more
// than the cap. Whatever comes out of the list goes into a single reply, so its size must never
// follow the number of connected hosts.
TEST_F(HostWorkerTest, TempHostListWithoutAPageIsRefused)
{
    ASSERT_TRUE(connectTempHost());

    const proto::router::TempHostList refused = tempHostList(0, 0);
    EXPECT_EQ(refused.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(refused.total_count(), 0);
    EXPECT_EQ(refused.host_size(), 0);

    const proto::router::TempHostList oversized =
        tempHostList(0, proto::router::kMaxTempHostPageSize + 1);
    EXPECT_EQ(oversized.error_code(), proto::router::kErrorInvalidRequest);
}

//--------------------------------------------------------------------------------------------------
// The Quick Support hosts and the unapproved hosts are two separate lists: each one names and counts
// only the hosts of its own kind, so the pages of one are not thinned out by the other.
TEST_F(HostWorkerTest, QuickSupportHostsAreListedApart)
{
    Peer* portable_host = connectTempHost(true);
    ASSERT_TRUE(portable_host);
    Peer* unapproved_host = connectTempHost();
    ASSERT_TRUE(unapproved_host);

    const proto::router::TempHostList unapproved = tempHostList(0, 2);
    ASSERT_EQ(unapproved.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(unapproved.total_count(), 1);
    ASSERT_EQ(unapproved.host_size(), 1);
    EXPECT_EQ(unapproved.host(0).temp_id(), unapproved_host->assigned_host_id.load());
    EXPECT_FALSE(unapproved.host(0).portable());

    const proto::router::TempHostList quick_support = tempHostList(0, 2, true);
    ASSERT_EQ(quick_support.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(quick_support.total_count(), 1);
    ASSERT_EQ(quick_support.host_size(), 1);
    EXPECT_EQ(quick_support.host(0).temp_id(), portable_host->assigned_host_id.load());
    EXPECT_TRUE(quick_support.host(0).portable());
}


//--------------------------------------------------------------------------------------------------
// Approval turns a temporary host into a permanent one, so a permanent id has nothing to approve.
// Carrying it out would write a second record for a machine that already has its own.
TEST_F(HostWorkerTest, PermanentHostIsNotApproved)
{
    ASSERT_TRUE(connectHost());

    HostWorkerTestPeer peer(host_worker_);
    EXPECT_EQ(peer.approveHost(host_id_), proto::router::kErrorInvalidEntryId);
}

//--------------------------------------------------------------------------------------------------
// A portable host forgets its key when it quits, so an approved record of it would never be used.
// The approval is refused.
TEST_F(HostWorkerTest, PortableHostIsNotApproved)
{
    Peer* portable_host = connectTempHost(true);
    ASSERT_TRUE(portable_host);

    HostWorkerTestPeer peer(host_worker_);
    EXPECT_EQ(peer.approveHost(portable_host->assigned_host_id.load()),
              proto::router::kErrorAccessDenied);
}

//--------------------------------------------------------------------------------------------------
// An unapproved host has no record to remove, so it is only told to remove itself. From then on it is
// neither listed nor reachable, and it cannot be approved on its way out.
TEST_F(HostWorkerTest, RemovedTempHostIsToldToRemoveItself)
{
    Peer* temp_host = connectTempHost();
    ASSERT_TRUE(temp_host);

    const HostId temp_id = temp_host->assigned_host_id.load();
    ASSERT_TRUE(waitFor([temp_id]() { return SharedHosts::instance().contains(temp_id); }));

    HostWorkerTestPeer peer(host_worker_);
    EXPECT_EQ(peer.removeHost(temp_id), proto::router::kErrorOk);
    EXPECT_TRUE(waitFor([temp_host]() { return temp_host->remove_command_received.load(); }));
    EXPECT_FALSE(SharedHosts::instance().contains(temp_id));

    const proto::router::TempHostList list = tempHostList(0, 1);
    ASSERT_EQ(list.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(list.total_count(), 0);

    EXPECT_EQ(peer.approveHost(temp_id), proto::router::kErrorInvalidEntryId);
}

//--------------------------------------------------------------------------------------------------
// The remove command uninstalls the application, and on the computer of a portable host that is the
// installed host. The removal is refused.
TEST_F(HostWorkerTest, PortableHostIsNotRemoved)
{
    Peer* portable_host = connectTempHost(true);
    ASSERT_TRUE(portable_host);

    HostWorkerTestPeer peer(host_worker_);
    EXPECT_EQ(peer.removeHost(portable_host->assigned_host_id.load()),
              proto::router::kErrorAccessDenied);
    EXPECT_FALSE(waitFor([portable_host]() { return portable_host->remove_command_received.load(); },
                         Seconds(1)));
}

//--------------------------------------------------------------------------------------------------
// The update worker asks for the update of a connected host, and the host gets the command with the
// parameters as they are.
TEST_F(HostWorkerTest, ConnectedHostIsSentTheUpdateCommand)
{
    Peer* peer = connectHost();
    ASSERT_TRUE(peer);

    const QByteArray params = R"({"key":"a2V5","port":8064,"version":"3.8.1"})";
    updateHost(params);

    ASSERT_TRUE(waitFor([peer]() { return peer->update_command_received.load(); }));
    EXPECT_EQ(QByteArray::fromStdString(peer->update_params), params);
}

//--------------------------------------------------------------------------------------------------
// The command for a host that is gone is dropped, not kept for the time the host comes back.
TEST_F(HostWorkerTest, UpdateCommandForDisconnectedHostIsDropped)
{
    Peer* first = connectHost();
    ASSERT_TRUE(first);

    closePeer(first);
    ASSERT_TRUE(waitFor([this]() { return !SharedHosts::instance().contains(host_id_); }));

    updateHost(R"({"version":"3.8.1"})");

    Peer* second = connectHost();
    ASSERT_TRUE(second);
    EXPECT_FALSE(waitFor([second]() { return second->update_command_received.load(); }, Seconds(1)));
}

//--------------------------------------------------------------------------------------------------
// A host that is told to remove itself is not sent the update command, connected as it still is.
TEST_F(HostWorkerTest, UpdateCommandForHostBeingRemovedIsDropped)
{
    Peer* peer = connectHost();
    ASSERT_TRUE(peer);
    ASSERT_TRUE(waitFor([this]() { return SharedHosts::instance().contains(host_id_); }));

    removeHost();
    ASSERT_TRUE(waitFor([this]() { return !SharedHosts::instance().contains(host_id_); }));
    ASSERT_FALSE(peer->disconnected.load());

    updateHost(R"({"version":"3.8.1"})");
    EXPECT_FALSE(waitFor([peer]() { return peer->update_command_received.load(); }, Seconds(1)));
}
