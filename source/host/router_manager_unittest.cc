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

#include "host/router_manager.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSettings>
#include <QTemporaryDir>
#include <QtEndian>

#include <gtest/gtest.h>

#include <asio/ip/tcp.hpp>
#include <asio/read.hpp>
#include <asio/write.hpp>

#include <array>
#include <atomic>
#include <condition_variable>
#include <ctime>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "base/build_config.h"
#include "base/serialization.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/random.h"
#include "base/crypto/x25519_key_pair.h"
#include "base/net/tcp_server.h"
#include "base/peer/client_authenticator.h"
#include "base/peer/relay_peer.h"
#include "base/threading/asio_event_dispatcher.h"
#include "base/threading/worker.h"
#include "host/database.h"
#include "host/host_storage.h"
#include "host/router_config_provider.h"
#include "host/system_settings.h"
#include "proto/key_exchange.h"
#include "proto/peer.h"
#include "proto/router.h"
#include "proto/router_constants.h"
#include "proto/router_host.h"

namespace {

// The waits exist to fail a broken test instead of hanging forever, not to measure anything.
const Seconds kWaitTimeout{ 30 };

// RouterManager, the pause between connect attempts.
constexpr Seconds kReconnectTimeout{ 10 };

// What the fixture writes into the database for the one-time password.
constexpr MilliSeconds kPasswordExpire{ 60 * 1000 };

const HostId kHostId = 1234;
const char kHostKey[] = "the-key-the-router-issued";

// HostStorage, the period the starts of the service are counted over.
const qint64 kServiceStartPeriod = 7 * 24 * 60 * 60;

// The loopback port range the stand probes for its listener.
constexpr quint16 kFirstPort = 48111;
constexpr quint16 kPortCount = 50;

// A config that behaves exactly like the database one but reports the host as portable, so the test
// can exercise the portable branch of the ID request without an embedded resource.
class PortableTestConfigProvider final : public RouterManager::ConfigProvider
{
public:
    explicit PortableTestConfigProvider(Database& database) : inner_(database) {}

    bool isPortable() const final { return true; }
    Address routerAddress() const final { return inner_.routerAddress(); }
    QByteArray routerPublicKey() const final { return inner_.routerPublicKey(); }
    bool setRouterPublicKey(const QByteArray& key) final { return inner_.setRouterPublicKey(key); }
    ProxySettings proxySettings() const final { return inner_.proxySettings(); }
    bool oneTimePassword() const final { return inner_.oneTimePassword(); }
    quint32 oneTimePasswordCharacters() const final { return inner_.oneTimePasswordCharacters(); }
    int oneTimePasswordLength() const final { return inner_.oneTimePasswordLength(); }
    MilliSeconds oneTimePasswordExpire() const final { return inner_.oneTimePasswordExpire(); }
    QByteArray hostKey() const final { return inner_.hostKey(); }
    bool setHostKey(const QByteArray& key) final { return inner_.setHostKey(key); }
    SecureByteArray mlkemSeed() final { return inner_.mlkemSeed(); }
    QVector<User> userList() const final { return inner_.userList(); }
    Database::PasswordProtection passwordProtectionState() const final
        { return inner_.passwordProtectionState(); }
    SharedPointer<UserList> createUserList() const final { return inner_.createUserList(); }

private:
    DatabaseConfigProvider inner_;
};

} // namespace

// A real worker thread of the host: it carries the database connection of its own thread and the
// clock that drives the channels created in it. What is put under test is created, driven and
// destroyed exactly where the host does it.
class HostTestWorker final : public Worker
{
public:
    // An empty |file_path| runs the worker without a database, for the peers of a stand.
    explicit HostTestWorker(const QString& file_path = QString())
        : Worker(Thread::AsioDispatcher, Seconds(1)),
          file_path_(file_path)
    {
        // Nothing
    }

    ~HostTestWorker() final = default;

    // Runs |work| in the worker thread and returns once it has finished. The caller is blocked
    // meanwhile, which keeps the test itself sequential.
    void invoke(const std::function<void()>& work)
    {
        std::mutex lock;
        std::condition_variable finished;
        bool done = false;

        post([&]()
        {
            work();

            std::lock_guard guard(lock);
            done = true;
            finished.notify_one();
        });

        std::unique_lock guard(lock);
        finished.wait(guard, [&]() { return done; });
    }

    // The connection of the worker thread. Only valid inside invoke().
    Database& database() { return *database_; }

protected:
    // Worker implementation.
    void onStart() final
    {
        if (file_path_.isEmpty())
            return;

        database_ = Database::openForTesting(file_path_);
        CHECK(database_);
    }

    void onStop() final
    {
        database_.reset();
    }

private:
    const QString file_path_;
    std::unique_ptr<Database> database_;

    Q_DISABLE_COPY_MOVE(HostTestWorker)
};

// Reaches into the manager from its own thread: drives the timer with a synthetic clock (the
// tests cannot wait the real timeouts out).
class RouterManagerTestPeer
{
public:
    explicit RouterManagerTestPeer(HostTestWorker* worker, RouterManager* manager)
        : worker_(worker),
          manager_(manager)
    {
        // Nothing
    }

    void fireTimer(TimePoint now)
    {
        worker_->invoke([&]() { manager_->onTimer(now); });
    }

private:
    HostTestWorker* worker_;
    RouterManager* manager_;
};

// The router channel of the host end to end. A real TcpServer plays the router on the loopback
// interface, with the same anonymous access the router grants hosts, and the manager under test is
// the real RouterManager against a temporary database and storage.
class RouterManagerTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(temp_dir_.isValid());

        // The host storage is opened anew on every access and lives in the scope of the machine.
        // Moving the scope into the temporary directory keeps the test off the real storage without
        // any test-only entry in the production code. Both scopes are redirected because the host
        // picks one by platform.
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, temp_dir_.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp_dir_.path());

        router_keys_ = X25519KeyPair::create();
        ASSERT_TRUE(router_keys_.isValid());

        router_mlkem_keys_ = MlkemKeyPair::create();
        ASSERT_TRUE(router_mlkem_keys_.isValid());

        std::unique_ptr<HostTestWorker> stand_worker = std::make_unique<HostTestWorker>();
        stand_worker_ = stand_worker.get();
        workers_.add(std::move(stand_worker));

        std::unique_ptr<HostTestWorker> host_worker =
            std::make_unique<HostTestWorker>(temp_dir_.path() + "/host.db3");
        host_worker_ = host_worker.get();
        workers_.add(std::move(host_worker));

        workers_.start();

        startRouterStand();
        ASSERT_NE(router_port_, 0);

        startFakeRelay();
        ASSERT_NE(relay_port_, 0);
    }

    void TearDown() override
    {
        host_worker_->invoke([this]() { delete manager_.data(); });

        stopRouterStand();

        stand_worker_->invoke([this]()
        {
            relay_acceptor_.reset();
            relay_peers_.clear();
        });
    }

    // Starts the stand and leaves the port it listens on in |router_port_|.
    void startRouterStand()
    {
        stand_worker_->invoke([this]()
        {
            server_ = new TcpServer();
            if (stand_has_x25519_key_)
                server_->setPrivateKey(router_keys_.privateKey());
            server_->setMlkemSeed(router_mlkem_keys_.seed());
            server_->setAnonymousAccess(
                ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_HOST);
            server_->setMaxConnectionsPerMinute(1000);

            QObject::connect(server_, &TcpServer::sig_newConnection, server_, [this]()
            {
                while (server_->hasReadyConnections())
                {
                    host_channel_ = server_->nextReadyConnection();

                    QObject::connect(host_channel_, &TcpChannel::sig_messageReceived,
                                     host_channel_,
                                     [this](quint8 /* channel_id */, const QByteArray& buffer)
                    {
                        proto::router::HostToRouter message;
                        if (!parse(buffer, &message))
                            return;

                        if (message.has_host_id_request())
                        {
                            last_request_ = message.host_id_request();
                            ++requests_received_;
                        }
                        else if (message.has_host_telemetry())
                        {
                            last_telemetry_ = message.host_telemetry();
                            ++telemetry_received_;
                        }
                    });

                    host_channel_->setPaused(false);
                    ++accepted_;
                }
            });

            if (router_port_ && server_->start(router_port_))
                return;

            for (quint16 candidate = kFirstPort; candidate < kFirstPort + kPortCount; ++candidate)
            {
                if (server_->start(candidate))
                {
                    router_port_ = candidate;
                    break;
                }
            }
        });
    }

    void stopRouterStand()
    {
        stand_worker_->invoke([this]()
        {
            delete host_channel_.data();
            delete server_.data();
        });
    }

    // One peer the fake relay accepted: the authentication frame it must send first, then the
    // socket the bridge pumps. Shared pointers keep a peer alive for its pending handlers.
    struct RelayPeerSocket
    {
        explicit RelayPeerSocket(asio::ip::tcp::socket socket)
            : socket(std::move(socket))
        {
            // Nothing
        }

        asio::ip::tcp::socket socket;
        quint8 size_buffer[4];
        std::vector<char> auth_message;
        std::array<char, 8192> data;
        bool ready = false;
        bool paired = false;
    };
    using RelayPeerSocketPtr = std::shared_ptr<RelayPeerSocket>;

    // The relay end of the offers, honest enough for a complete handshake: every peer sends the
    // authentication frame of the relay protocol, and two ready peers are bridged byte for byte.
    void startFakeRelay()
    {
        relay_key_pair_ = X25519KeyPair::create();
        ASSERT_TRUE(relay_key_pair_.isValid());
        relay_iv_ = Random::byteArray(12).toStdString();
        relay_secret_ = Random::byteArray(16).toStdString();

        stand_worker_->invoke([this]()
        {
            relay_acceptor_ =
                std::make_unique<asio::ip::tcp::acceptor>(AsioEventDispatcher::ioContext());

            const asio::ip::tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), 0);
            std::error_code error_code;

            relay_acceptor_->open(endpoint.protocol(), error_code);
            ASSERT_FALSE(error_code) << error_code.message();
            relay_acceptor_->bind(endpoint, error_code);
            ASSERT_FALSE(error_code) << error_code.message();
            relay_acceptor_->listen(asio::socket_base::max_listen_connections, error_code);
            ASSERT_FALSE(error_code) << error_code.message();

            relay_port_ = relay_acceptor_->local_endpoint().port();
            acceptNextRelayConnection();
        });
    }

    // Keeps one accept in flight. Runs in the stand thread.
    void acceptNextRelayConnection()
    {
        relay_acceptor_->async_accept(
            [this](const std::error_code& error_code, asio::ip::tcp::socket socket)
        {
            if (error_code)
                return;

            ++relay_accepted_;

            relay_peers_.push_back(std::make_shared<RelayPeerSocket>(std::move(socket)));
            readPeerAuthentication(relay_peers_.back());

            acceptNextRelayConnection();
        });
    }

    // The size-prefixed frame every peer opens with. The real relay checks the secret inside; the
    // bridge only needs the frame out of the way of the session bytes.
    void readPeerAuthentication(const RelayPeerSocketPtr& peer)
    {
        asio::async_read(peer->socket, asio::buffer(peer->size_buffer),
            [this, peer](const std::error_code& error_code, size_t /* bytes */)
        {
            if (error_code)
                return;

            const quint32 size = qFromBigEndian<quint32>(peer->size_buffer);
            if (!size || size > 64 * 1024)
                return;

            peer->auth_message.resize(size);
            asio::async_read(peer->socket, asio::buffer(peer->auth_message),
                [this, peer](const std::error_code& error_code, size_t /* bytes */)
            {
                if (error_code)
                    return;

                peer->ready = true;
                pairRelayPeers();
            });
        });
    }

    void pairRelayPeers()
    {
        RelayPeerSocketPtr first;
        for (const RelayPeerSocketPtr& peer : relay_peers_)
        {
            if (!peer->ready || peer->paired)
                continue;

            if (!first)
            {
                first = peer;
                continue;
            }

            first->paired = peer->paired = true;
            forwardRelayData(first, peer);
            forwardRelayData(peer, first);
            return;
        }
    }

    void forwardRelayData(const RelayPeerSocketPtr& from, const RelayPeerSocketPtr& to)
    {
        from->socket.async_read_some(asio::buffer(from->data),
            [this, from, to](const std::error_code& error_code, size_t bytes)
        {
            if (error_code)
            {
                // A relay ends the whole session once one of its sides is gone.
                std::error_code ignored_code;
                to->socket.close(ignored_code);
                return;
            }

            asio::async_write(to->socket, asio::buffer(from->data.data(), bytes),
                [this, from, to](const std::error_code& error_code, size_t /* bytes */)
            {
                if (error_code)
                    return;

                forwardRelayData(from, to);
            });
        });
    }

    // The credentials of the fake relay, the same for both peers of a brokered connection.
    void fillRelayCredentials(proto::router::RelayCredentials* relay)
    {
        relay->set_host("127.0.0.1");
        relay->set_port(relay_port_);
        relay->set_secret(relay_secret_);

        proto::router::RelayKey* key = relay->mutable_key();
        key->set_key_id(1);
        key->set_type(proto::router::RelayKey::TYPE_X25519);
        key->set_encryption(proto::router::RelayKey::ENCRYPTION_AES256_GCM);
        key->set_public_key(relay_key_pair_.publicKey().toStdString());
        key->set_iv(relay_iv_);
    }

    // Sends the connection offer the way the router does, pointing the manager at the fake relay.
    void sendConnectionOffer()
    {
        stand_worker_->invoke([&]()
        {
            proto::router::RouterToHost message;
            proto::router::ConnectionOffer* offer = message.mutable_connection_offer();
            offer->set_error_code(proto::router::kErrorOk);

            fillRelayCredentials(offer->mutable_relay());

            host_channel_->send(0, serialize(message));
        });
    }

    // The client end of a brokered connection: RelayPeer and the anonymous authenticator, built
    // from the offer the way the network worker of the client builds them.
    struct ClientPeer
    {
        QPointer<RelayPeer> peer;
        QPointer<TcpChannel> channel;
        std::atomic<bool> ready { false };
        std::atomic<bool> failed { false };
        std::atomic<int> messages_received { 0 };
        std::mutex lock;
        QByteArray last_message;
    };

    // Starts the connection of |client| to the fake relay, authenticating against the host by
    // |user_name| and |password| over SRP. |session_type| is what the client came for.
    void connectClientPeer(ClientPeer* client, const QString& user_name, const SecureString& password,
                           quint32 session_type)
    {
        stand_worker_->invoke([&]()
        {
            ClientAuthenticator* authenticator = new ClientAuthenticator();
            authenticator->setIdentify(proto::key_exchange::IDENTIFY_SRP);
            authenticator->setUserName(user_name);
            authenticator->setPassword(password);
            authenticator->setSessionType(session_type);

            client->peer = new RelayPeer(authenticator, nullptr);

            QObject::connect(client->peer, &RelayPeer::sig_connectionError, client->peer,
                             [client](TcpChannel::ErrorCode /* error_code */, bool /* relay_connected */)
            {
                client->failed = true;
            });

            QObject::connect(client->peer, &RelayPeer::sig_connectionReady, client->peer,
                             [client]()
            {
                client->channel = client->peer->takeChannel();

                QObject::connect(client->channel, &TcpChannel::sig_messageReceived,
                                 client->channel,
                                 [client](quint8 /* channel_id */, const QByteArray& buffer)
                {
                    std::lock_guard guard(client->lock);
                    client->last_message = buffer;
                    ++client->messages_received;
                });

                client->channel->setPaused(false);
                client->ready = true;
            });

            proto::router::ConnectionOffer offer;
            offer.set_error_code(proto::router::kErrorOk);
            fillRelayCredentials(offer.mutable_relay());

            client->peer->start(offer, ProxySettings());
        });
    }

    // The teardown of the client end, in the thread it lives in.
    void closeClientPeer(ClientPeer* client)
    {
        stand_worker_->invoke([client]()
        {
            delete client->channel.data();
            delete client->peer.data();
        });
    }

    // Answers the pending id request the way the router does.
    void sendIdResponse(std::string_view error_code, HostId host_id, std::string_view key)
    {
        stand_worker_->invoke([&]()
        {
            proto::router::RouterToHost message;
            proto::router::HostIdResponse* response = message.mutable_host_id_response();
            response->set_error_code(std::string(error_code));

            if (host_id != kInvalidHostId)
                response->set_host_id(host_id);
            if (!key.empty())
                response->set_key(std::string(key));

            host_channel_->send(0, serialize(message));
        });
    }

    // Sends the host command |name| with |params| the way the router does.
    void sendCommand(const char* name, const std::string& params)
    {
        stand_worker_->invoke([&]()
        {
            proto::router::RouterToHost message;
            message.mutable_host_command()->set_command_name(name);
            message.mutable_host_command()->set_params(params);
            host_channel_->send(0, serialize(message));
        });
    }

    // Creates the manager in its worker thread, pointed at the stand, with the one-time password
    // switched by |one_time_password|.
    void startManager(bool one_time_password = false, bool portable = false)
    {
        host_worker_->invoke([this, one_time_password, portable]()
        {
            Database& database = host_worker_->database();

            // The default port must differ from the stand port, or toString() would omit the
            // port and the read would put the standard one back.
            Address address(kDefaultRouterHostTcpPort);
            address.setHost("127.0.0.1");
            address.setPort(router_port_);

            ASSERT_TRUE(database.setRouterEnabled(true));
            ASSERT_TRUE(database.setRouterAddress(address));
            ASSERT_TRUE(database.setRouterPublicKey(router_keys_.publicKey()));
            ASSERT_TRUE(database.setOneTimePassword(one_time_password));
            ASSERT_TRUE(database.setOneTimePasswordExpire(kPasswordExpire));

            std::unique_ptr<RouterManager::ConfigProvider> config;
            if (portable)
                config = std::make_unique<PortableTestConfigProvider>(database);
            else
                config = std::make_unique<DatabaseConfigProvider>(database);

            manager_ = new RouterManager(std::move(config));

            QObject::connect(manager_, &RouterManager::sig_credentialsChanged, manager_,
                             [this](HostId host_id, const SecureString& password)
            {
                credentials_host_id_ = host_id;

                std::lock_guard guard(password_lock_);
                last_password_ = password;
                ++credentials_received_;
            });

            manager_->start();
        });
    }

    // Polls |condition| until it holds. The wait bounds a broken test, the condition is what the
    // test is actually about.
    [[nodiscard]] static bool waitFor(const std::function<bool()>& condition)
    {
        const TimePoint give_up = Clock::now() + kWaitTimeout;
        while (Clock::now() < give_up)
        {
            if (condition())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        return false;
    }

    // The password the manager reported last. Guarded: the signal fires in the host worker thread.
    SecureString lastPassword()
    {
        std::lock_guard guard(password_lock_);
        return last_password_;
    }

    QTemporaryDir temp_dir_;

    X25519KeyPair router_keys_;
    MlkemKeyPair router_mlkem_keys_;
    bool stand_has_x25519_key_ = true;
    quint16 router_port_ = 0;

    WorkerManager workers_;
    HostTestWorker* stand_worker_ = nullptr;
    HostTestWorker* host_worker_ = nullptr;

    std::unique_ptr<asio::ip::tcp::acceptor> relay_acceptor_;
    std::vector<RelayPeerSocketPtr> relay_peers_;
    X25519KeyPair relay_key_pair_;
    std::string relay_iv_;
    std::string relay_secret_;
    quint16 relay_port_ = 0;
    std::atomic<int> relay_accepted_ { 0 };

    QPointer<TcpServer> server_;
    QPointer<TcpChannel> host_channel_;
    proto::router::HostIdRequest last_request_;
    std::atomic<int> accepted_ { 0 };
    std::atomic<int> requests_received_ { 0 };
    proto::router::HostTelemetry last_telemetry_;
    std::atomic<int> telemetry_received_ { 0 };

    QPointer<RouterManager> manager_;
    std::atomic<HostId> credentials_host_id_ { kInvalidHostId };
    std::atomic<int> credentials_received_ { 0 };

    std::mutex password_lock_;
    SecureString last_password_;
};

//--------------------------------------------------------------------------------------------------
// A host that has no key yet asks for a new id, reports its hardware id, and keeps what the router
// issues: the key, the id, and the credentials it announces to the user.
TEST_F(RouterManagerTest, NewHostAsksForANewIdAndKeepsTheIssuedKey)
{
    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    EXPECT_EQ(last_request_.type(), proto::router::HostIdRequest::NEW_ID);
    EXPECT_FALSE(last_request_.hw_id().empty());

    // An installed host is never portable.
    EXPECT_FALSE(last_request_.portable());

    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);

    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    QByteArray host_key;
    host_worker_->invoke([&]() { host_key = host_worker_->database().hostKey(); });
    EXPECT_EQ(host_key, QByteArray(kHostKey));

    HostStorage storage;
    EXPECT_EQ(storage.lastHostId(), kHostId);
}

//--------------------------------------------------------------------------------------------------
// A host with a stored key presents it. A router that does not know the key sends the host down
// the new-id path, so a wiped router database heals by itself.
//--------------------------------------------------------------------------------------------------
// A portable host asks for a new id and marks the request portable, so the router issues a temporary
// id that cannot be approved.
TEST_F(RouterManagerTest, PortableHostMarksTheRequestPortable)
{
    startManager(false, /* portable */ true);

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    EXPECT_EQ(last_request_.type(), proto::router::HostIdRequest::NEW_ID);
    EXPECT_TRUE(last_request_.portable());
}

//--------------------------------------------------------------------------------------------------
// A portable host sends no telemetry, even on request, and leaves the storage of the installed host
// as it is.
TEST_F(RouterManagerTest, PortableHostSendsNoTelemetryAndKeepsNoStorage)
{
    startManager(false, /* portable */ true);

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, std::string_view());
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    sendCommand(proto::router::kCommandHostTelemetry, std::string());

    // The host answers the next message with a new ID request. The connection keeps the order, so a
    // report sent for the command would have come before it.
    sendIdResponse(proto::router::kErrorNotFound, kInvalidHostId, std::string_view());
    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 2; }));

    EXPECT_EQ(telemetry_received_.load(), 0);

    HostStorage storage;
    EXPECT_EQ(storage.lastHostId(), kInvalidHostId);
    EXPECT_EQ(storage.routerConnectCount(), 0);
}

//--------------------------------------------------------------------------------------------------
TEST_F(RouterManagerTest, UnknownKeyIsResetAndANewIdIsRequested)
{
    host_worker_->invoke([this]()
    {
        ASSERT_TRUE(host_worker_->database().setHostKey(QByteArrayLiteral("the-key-the-router-forgot")));
    });

    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    EXPECT_EQ(last_request_.type(), proto::router::HostIdRequest::EXISTING_ID);
    EXPECT_FALSE(last_request_.key().empty());

    sendIdResponse(proto::router::kErrorNotFound, kInvalidHostId, std::string_view());

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 2; }));
    EXPECT_EQ(last_request_.type(), proto::router::HostIdRequest::NEW_ID);
}

//--------------------------------------------------------------------------------------------------
// The router going away drops the credentials, and the host comes back on its own once the
// reconnect pause passes.
TEST_F(RouterManagerTest, ReconnectsAfterTheRouterIsLost)
{
    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    stopRouterStand();

    // The loss is reported as soon as the manager notices it.
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kInvalidHostId; }));

    startRouterStand();
    ASSERT_NE(router_port_, 0);

    // The real pause is ten seconds; the synthetic clock crosses it at once.
    RouterManagerTestPeer timer(host_worker_, manager_);
    const TimePoint after_pause = Clock::now() + kReconnectTimeout + Seconds(1);

    ASSERT_TRUE(waitFor([&]()
    {
        timer.fireTimer(after_pause);
        return requests_received_.load() >= 2;
    }));

    // The host knows its key now, so it comes back with it.
    EXPECT_EQ(last_request_.type(), proto::router::HostIdRequest::EXISTING_ID);
}

//--------------------------------------------------------------------------------------------------
// The ML-KEM key the router hands over replaces the X25519 one, and the next connection gets by
// without the X25519 key.
TEST_F(RouterManagerTest, RouterMlkemKeyReplacesTheX25519Key)
{
    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));

    QByteArray stored_key;
    host_worker_->invoke([&]() { stored_key = host_worker_->database().routerPublicKey(); });
    EXPECT_EQ(stored_key, router_mlkem_keys_.publicKey());

    stopRouterStand();
    stand_has_x25519_key_ = false;
    startRouterStand();
    ASSERT_NE(router_port_, 0);

    RouterManagerTestPeer timer(host_worker_, manager_);
    const TimePoint after_pause = Clock::now() + kReconnectTimeout + Seconds(1);

    ASSERT_TRUE(waitFor([&]()
    {
        timer.fireTimer(after_pause);
        return requests_received_.load() >= 2;
    }));
}

//--------------------------------------------------------------------------------------------------
// The host reports its telemetry as soon as it has an id. A change of its settings is reported on the
// timer, at most once a minute.
TEST_F(RouterManagerTest, TelemetryIsSentWithTheIdAndOnSettingsChanges)
{
    SystemSettings settings;
    settings.setUpdateChannel("beta");
    settings.setAutoUpdateEnabled(false);
    settings.setUpdateCheckFrequency(3);
    settings.setUpdateServer("https://updates.example.com");
    settings.sync();

    HostStorage storage;
    storage.setLastUpdateCheck(1000);
    storage.setUpdateCheckResult("no_update");

    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 1; }));

    RouterManagerTestPeer timer(host_worker_, manager_);
    const TimePoint now = Clock::now();

    QJsonObject telemetry =
        QJsonDocument::fromJson(QByteArray::fromStdString(last_telemetry_.json())).object();
    EXPECT_EQ(telemetry.value("version").toInt(), proto::router::kTelemetryVersion);
    EXPECT_EQ(telemetry.value("update").toObject().value("channel").toString(), "beta");
    EXPECT_EQ(telemetry.value("update").toObject().value("address").toString(),
              "https://updates.example.com");
    EXPECT_FALSE(telemetry.value("update").toObject().value("auto_update").toBool(true));
    EXPECT_EQ(telemetry.value("update").toObject().value("check_frequency").toInt(), 3);
    EXPECT_EQ(telemetry.value("update").toObject().value("last_check_time").toInteger(), 1000);
    EXPECT_EQ(telemetry.value("update").toObject().value("last_check_result").toString(), "no_update");

    settings.setUpdateChannel("stable");
    settings.sync();

    // What the service does when it sees the settings file change.
    host_worker_->invoke([this]() { manager_->onSettingsChanged(); });

    // A minute has not passed since the previous report, so this one waits.
    timer.fireTimer(now + Seconds(10));
    std::this_thread::sleep_for(MilliSeconds(200));
    EXPECT_EQ(telemetry_received_.load(), 1);

    timer.fireTimer(now + Minutes(1));
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 2; }));

    telemetry = QJsonDocument::fromJson(QByteArray::fromStdString(last_telemetry_.json())).object();
    EXPECT_EQ(telemetry.value("update").toObject().value("channel").toString(), "stable");
    EXPECT_EQ(telemetry.value("update").toObject().value("check_frequency").toInt(), 3);
}

//--------------------------------------------------------------------------------------------------
// An update check marks the telemetry outdated, and the next report carries its time and result.
TEST_F(RouterManagerTest, TelemetryIsSentAfterAnUpdateCheck)
{
    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 1; }));

    RouterManagerTestPeer timer(host_worker_, manager_);
    const TimePoint now = Clock::now();

    // What the update worker does when a check finishes.
    HostStorage storage;
    storage.setLastUpdateCheck(2000);
    storage.setUpdateCheckResult("check_failed");
    host_worker_->invoke([this]() { manager_->onTelemetryChanged(); });

    timer.fireTimer(now + Minutes(1));
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 2; }));

    const QJsonObject telemetry =
        QJsonDocument::fromJson(QByteArray::fromStdString(last_telemetry_.json())).object();
    EXPECT_EQ(telemetry.value("update").toObject().value("last_check_time").toInteger(), 2000);
    EXPECT_EQ(telemetry.value("update").toObject().value("last_check_result").toString(), "check_failed");
}

//--------------------------------------------------------------------------------------------------
// The report counts the users of the host and the enabled ones among them, without naming anyone.
TEST_F(RouterManagerTest, TelemetryCountsUsers)
{
    host_worker_->invoke([this]()
    {
        Database& database = host_worker_->database();

        User enabled_user = User::create("john", SecureString(QString("password")));
        enabled_user.flags = User::ENABLED;
        ASSERT_TRUE(database.addUser(enabled_user));
        ASSERT_TRUE(database.addUser(User::create("mary", SecureString(QString("password")))));
    });

    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 1; }));

    const QJsonObject users = QJsonDocument::fromJson(
        QByteArray::fromStdString(last_telemetry_.json())).object().value("users").toObject();
    EXPECT_EQ(users.value("total").toInt(), 2);
    EXPECT_EQ(users.value("enabled").toInt(), 1);

    EXPECT_EQ(last_telemetry_.json().find("john"), std::string::npos);
    EXPECT_EQ(last_telemetry_.json().find("mary"), std::string::npos);
}

//--------------------------------------------------------------------------------------------------
// The report carries the last start of the service and the number of starts in the last 7 days.
// When a start leaves them, the host reports the smaller number by itself.
TEST_F(RouterManagerTest, TelemetryCountsServiceStarts)
{
    const qint64 current_time = std::time(nullptr);

    QStringList starts;
    starts.append(QString::number(current_time - kServiceStartPeriod - 60));
    starts.append(QString::number(current_time - kServiceStartPeriod + 60 * 60));
    starts.append(QString::number(current_time - 60));

    QSettings settings(QSettings::IniFormat, QSettings::SystemScope, "aspia", "host_storage");
    settings.setValue("service_starts", starts);
    settings.sync();

    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 1; }));

    QJsonObject general = QJsonDocument::fromJson(
        QByteArray::fromStdString(last_telemetry_.json())).object().value("general").toObject();
    EXPECT_EQ(general.value("start_time").toInteger(), current_time - 60);
    EXPECT_EQ(general.value("start_count").toInt(), 2);

    // The test does not wait for the second start to leave the days, it moves the start out of them.
    starts[1] = starts[0];
    settings.setValue("service_starts", starts);
    settings.sync();

    RouterManagerTestPeer timer(host_worker_, manager_);
    timer.fireTimer(Clock::now() + Minutes(31));
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 2; }));

    general = QJsonDocument::fromJson(
        QByteArray::fromStdString(last_telemetry_.json())).object().value("general").toObject();
    EXPECT_EQ(general.value("start_count").toInt(), 1);
}

//--------------------------------------------------------------------------------------------------
// The report carries the last incoming connection and the successful and failed logins of the last
// 7 days and since the service start.
TEST_F(RouterManagerTest, TelemetryCarriesConnects)
{
    const qint64 current_time = std::time(nullptr);

    QSettings settings(QSettings::IniFormat, QSettings::SystemScope, "aspia", "host_storage");
    settings.setValue("service_starts", QStringList{ QString::number(current_time - 100) });
    settings.setValue("successful_logins", QStringList{ QString::number(current_time - 300),
                                                        QString::number(current_time - 250),
                                                        QString::number(current_time - 40) });
    settings.setValue("failed_logins", QStringList{ QString::number(current_time - 200),
                                                    QString::number(current_time - 50) });
    settings.setValue("last_client_connect_time", 5000);
    settings.sync();

    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 1; }));

    const QJsonObject connects = QJsonDocument::fromJson(
        QByteArray::fromStdString(last_telemetry_.json())).object().value("connects").toObject();
    EXPECT_EQ(connects.value("last_connect_time").toInteger(), 5000);
    EXPECT_EQ(connects.value("logins").toInt(), 3);
    EXPECT_EQ(connects.value("logins_since_start").toInt(), 1);
    EXPECT_EQ(connects.value("failed_logins").toInt(), 2);
    EXPECT_EQ(connects.value("failed_logins_since_start").toInt(), 1);
}

//--------------------------------------------------------------------------------------------------
// The connection that delivers the report is already counted in it.
TEST_F(RouterManagerTest, TelemetryCarriesRouterConnects)
{
    const qint64 current_time = std::time(nullptr);

    QSettings settings(QSettings::IniFormat, QSettings::SystemScope, "aspia", "host_storage");
    settings.setValue("service_starts", QStringList{ QString::number(current_time - 100) });
    settings.setValue("router_connects", QStringList{ QString::number(current_time - 200) });
    settings.sync();

    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 1; }));

    const QJsonObject router = QJsonDocument::fromJson(
        QByteArray::fromStdString(last_telemetry_.json())).object().value("router").toObject();
    EXPECT_EQ(router.value("connects").toInt(), 2);
    EXPECT_EQ(router.value("connects_since_start").toInt(), 1);
}

//--------------------------------------------------------------------------------------------------
// The router can ask for the telemetry at any time, and the host answers at once, without waiting
// for the minute to pass since the previous report.
TEST_F(RouterManagerTest, TelemetryIsSentOnRouterCommand)
{
    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 1; }));

    sendCommand(proto::router::kCommandHostTelemetry, std::string());
    ASSERT_TRUE(waitFor([this]() { return telemetry_received_.load() >= 2; }));
}

//--------------------------------------------------------------------------------------------------
// The host passes the guid of the update on as the router gave it. A router that gives none is served too.
TEST_F(RouterManagerTest, UpdateCommandCarriesGuidOfUpdate)
{
    startManager();

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    std::atomic_int commands_received = 0;
    QString last_update_guid;

    host_worker_->invoke([&]()
    {
        QObject::connect(manager_, &RouterManager::sig_updateFromRouter, manager_,
            [&](const QString& /* address */, quint16 /* port */, const QByteArray& /* public_key */,
                const QVersionNumber& /* version */, const QString& update_guid)
        {
            last_update_guid = update_guid;
            ++commands_received;
        });
    });

    sendCommand(proto::router::kCommandHostUpdate, R"({ "guid": "update-1", "version": "9.9.9", "port": 8064, "key": "a2V5" })");
    ASSERT_TRUE(waitFor([&]() { return commands_received.load() >= 1; }));
    EXPECT_EQ(last_update_guid, QString("update-1"));

    sendCommand(proto::router::kCommandHostUpdate, R"({ "version": "9.9.9", "port": 8064, "key": "a2V5" })");
    ASSERT_TRUE(waitFor([&]() { return commands_received.load() >= 2; }));
    EXPECT_TRUE(last_update_guid.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// The one-time password lives until its expiration and is replaced then. What the user sees stays
// in step with what the authenticator accepts.
TEST_F(RouterManagerTest, OneTimePasswordRotatesWhenItExpires)
{
    startManager(true);

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    const SecureString first_password = lastPassword();
    ASSERT_FALSE(first_password.isEmpty());

    const int seen = credentials_received_.load();

    RouterManagerTestPeer timer(host_worker_, manager_);
    timer.fireTimer(Clock::now() + DurationCast<Seconds>(kPasswordExpire) + Seconds(1));

    ASSERT_TRUE(waitFor([&]() { return credentials_received_.load() > seen; }));
    EXPECT_FALSE(lastPassword().isEmpty());
    EXPECT_NE(lastPassword(), first_password);
}

//--------------------------------------------------------------------------------------------------
// The password the user has already read out keeps working until it expires. Neither a write to
// the settings the password does not depend on, nor a change of the allowed session types, takes
// it away from the person it was given to.
TEST_F(RouterManagerTest, OneTimePasswordSurvivesUnrelatedSettingsChanges)
{
    startManager(true);

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    const SecureString first_password = lastPassword();
    ASSERT_FALSE(first_password.isEmpty());

    // What the service does when it sees the settings file change.
    host_worker_->invoke([this]() { manager_->onSettingsChanged(); });
    EXPECT_EQ(lastPassword(), first_password);

    // What the user interface does when the allowed session types are ticked off.
    host_worker_->invoke([this]()
    {
        manager_->onOneTimeSessionsChanged(proto::peer::SESSION_TYPE_DESKTOP);
    });
    EXPECT_EQ(lastPassword(), first_password);
}

//--------------------------------------------------------------------------------------------------
// Asking for a new password is the one thing that does take the current one away, and what the user
// is shown afterwards is the password that was actually put in place.
TEST_F(RouterManagerTest, ExplicitRequestReplacesTheOneTimePassword)
{
    startManager(true);

    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));
    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    const SecureString first_password = lastPassword();
    ASSERT_FALSE(first_password.isEmpty());

    const int seen = credentials_received_.load();

    host_worker_->invoke([this]() { manager_->onNewOneTimePassword(); });

    EXPECT_GT(credentials_received_.load(), seen);
    EXPECT_FALSE(lastPassword().isEmpty());
    EXPECT_NE(lastPassword(), first_password);
}

//--------------------------------------------------------------------------------------------------
// The whole path of a brokered connection: the offer brings the relay credentials to both ends and
// the SRP handshake against the one-time user runs through the relay. The channel that comes out
// carries the session bytes both ways.
TEST_F(RouterManagerTest, PasswordOpensTheChannel)
{
    startManager(true);
    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));

    host_worker_->invoke([this]()
    {
        manager_->onOneTimeSessionsChanged(proto::peer::SESSION_TYPE_DESKTOP);
    });

    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    const SecureString password = lastPassword();
    ASSERT_FALSE(password.isEmpty());

    sendConnectionOffer();

    ClientPeer client;
    connectClientPeer(&client, '#' + hostIdToString(kHostId), password,
                      proto::peer::SESSION_TYPE_DESKTOP);
    ASSERT_TRUE(waitFor([&]() { return client.ready.load(); }));

    // The host end comes out of the manager the way the host takes it into a session.
    TcpChannel* host_channel = nullptr;
    std::atomic<int> host_messages { 0 };
    std::mutex host_lock;
    QByteArray host_last_message;

    ASSERT_TRUE(waitFor([&]()
    {
        host_worker_->invoke([&]()
        {
            if (!manager_->hasReadyConnections())
                return;

            std::optional<RouterManager::ReadyConnection> ready =
                manager_->nextReadyConnection();
            ASSERT_TRUE(ready.has_value());

            host_channel = ready->tcp_channel;
            QObject::connect(host_channel, &TcpChannel::sig_messageReceived, host_channel,
                             [&](quint8 /* channel_id */, const QByteArray& buffer)
            {
                std::lock_guard guard(host_lock);
                host_last_message = buffer;
                ++host_messages;
            });

            host_channel->setPaused(false);
        });

        return host_channel != nullptr;
    }));

    // The session bytes make it through the relay in both directions.
    stand_worker_->invoke([&]() { client.channel->send(1, QByteArray("hello-from-client")); });
    ASSERT_TRUE(waitFor([&]() { return host_messages.load() >= 1; }));
    {
        std::lock_guard guard(host_lock);
        EXPECT_EQ(host_last_message, QByteArray("hello-from-client"));
    }

    host_worker_->invoke([&]() { host_channel->send(1, QByteArray("hello-from-host")); });
    ASSERT_TRUE(waitFor([&]() { return client.messages_received.load() >= 1; }));
    {
        std::lock_guard guard(client.lock);
        EXPECT_EQ(client.last_message, QByteArray("hello-from-host"));
    }

    host_worker_->invoke([&]() { delete host_channel; });
    closeClientPeer(&client);
}

//--------------------------------------------------------------------------------------------------
// The password is the one anchor the client has. A client that presents a different one must not
// end up on the channel of the host: the handshake dies instead.
TEST_F(RouterManagerTest, WrongPasswordFailsTheHandshake)
{
    startManager(true);
    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));

    host_worker_->invoke([this]()
    {
        manager_->onOneTimeSessionsChanged(proto::peer::SESSION_TYPE_DESKTOP);
    });

    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    sendConnectionOffer();

    ClientPeer client;
    connectClientPeer(&client, '#' + hostIdToString(kHostId), SecureString(QString("wrong")),
                      proto::peer::SESSION_TYPE_DESKTOP);

    ASSERT_TRUE(waitFor([&]() { return client.failed.load(); }));
    EXPECT_FALSE(client.ready.load());

    host_worker_->invoke([this]() { EXPECT_FALSE(manager_->hasReadyConnections()); });

    EXPECT_TRUE(waitFor([this]()
    {
        int failed_logins = 0;
        host_worker_->invoke([&]() { failed_logins = HostStorage().failedLoginCount(); });
        return failed_logins == 1;
    }));

    closeClientPeer(&client);
}

//--------------------------------------------------------------------------------------------------
// A portable host keeps no storage of its own, so a wrong password is not counted there.
TEST_F(RouterManagerTest, PortableHostCountsNoFailedLogins)
{
    startManager(true, /* portable */ true);
    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));

    host_worker_->invoke([this]()
    {
        manager_->onOneTimeSessionsChanged(proto::peer::SESSION_TYPE_DESKTOP);
    });

    sendIdResponse(proto::router::kErrorOk, kHostId, std::string_view());
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    sendConnectionOffer();

    ClientPeer stranger;
    connectClientPeer(&stranger, '#' + hostIdToString(kHostId), SecureString(QString("wrong")),
                      proto::peer::SESSION_TYPE_DESKTOP);

    ASSERT_TRUE(waitFor([&]() { return stranger.failed.load(); }));
    closeClientPeer(&stranger);

    // A connection that gets in after the failed one shows that the host is done with the latter.
    sendConnectionOffer();

    ClientPeer client;
    connectClientPeer(&client, '#' + hostIdToString(kHostId), lastPassword(),
                      proto::peer::SESSION_TYPE_DESKTOP);
    ASSERT_TRUE(waitFor([&]() { return client.ready.load(); }));

    int failed_logins = -1;
    host_worker_->invoke([&]() { failed_logins = HostStorage().failedLoginCount(); });
    EXPECT_EQ(failed_logins, 0);

    closeClientPeer(&client);
}

//--------------------------------------------------------------------------------------------------
// A peer that leaves before it names a user has not tried any password, so it is not counted.
TEST_F(RouterManagerTest, PeerGoneBeforeIdentificationIsNotAFailedLogin)
{
    startManager(true);
    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));

    host_worker_->invoke([this]()
    {
        manager_->onOneTimeSessionsChanged(proto::peer::SESSION_TYPE_DESKTOP);
    });

    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    sendConnectionOffer();

    {
        const asio::ip::tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), relay_port_);

        asio::io_context io_context;
        asio::ip::tcp::socket socket(io_context);
        std::error_code error_code;

        socket.connect(endpoint, error_code);
        ASSERT_FALSE(error_code);

        // The frame every peer of the relay opens with, and not a byte of the handshake after it.
        const quint8 authentication[] = { 0, 0, 0, 1, 0 };
        asio::write(socket, asio::buffer(authentication), error_code);
        ASSERT_FALSE(error_code);

        // The host and this peer are both at the relay, which bridges them.
        ASSERT_TRUE(waitFor([this]() { return relay_accepted_.load() >= 2; }));
    }

    // A connection that gets in after the lost one shows that the host is done with the latter.
    sendConnectionOffer();

    ClientPeer client;
    connectClientPeer(&client, '#' + hostIdToString(kHostId), lastPassword(),
                      proto::peer::SESSION_TYPE_DESKTOP);
    ASSERT_TRUE(waitFor([&]() { return client.ready.load(); }));

    int failed_logins = -1;
    host_worker_->invoke([&]() { failed_logins = HostStorage().failedLoginCount(); });
    EXPECT_EQ(failed_logins, 0);

    closeClientPeer(&client);
}

//--------------------------------------------------------------------------------------------------
// The one-time user opens the session types ticked in the settings and nothing else. A client
// with the right password but another type is refused by the host end of the handshake.
TEST_F(RouterManagerTest, PasswordOpensTheAllowedSessionTypesOnly)
{
    startManager(true);
    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));

    host_worker_->invoke([this]()
    {
        manager_->onOneTimeSessionsChanged(proto::peer::SESSION_TYPE_DESKTOP);
    });

    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    const SecureString password = lastPassword();
    ASSERT_FALSE(password.isEmpty());

    sendConnectionOffer();

    ClientPeer client;
    connectClientPeer(&client, '#' + hostIdToString(kHostId), password,
                      proto::peer::SESSION_TYPE_FILE_TRANSFER);

    ASSERT_TRUE(waitFor([&]() { return client.failed.load(); }));
    EXPECT_FALSE(client.ready.load());

    host_worker_->invoke([this]() { EXPECT_FALSE(manager_->hasReadyConnections()); });
    closeClientPeer(&client);
}

//--------------------------------------------------------------------------------------------------
// A client that comes through the relay gets the same ML-KEM key of the host as a direct one.
TEST_F(RouterManagerTest, ClientGetsTheKeyOfTheHost)
{
    startManager(true);
    ASSERT_TRUE(waitFor([this]() { return requests_received_.load() >= 1; }));

    host_worker_->invoke([this]()
    {
        manager_->onOneTimeSessionsChanged(proto::peer::SESSION_TYPE_DESKTOP);
    });

    sendIdResponse(proto::router::kErrorOk, kHostId, kHostKey);
    ASSERT_TRUE(waitFor([this]() { return credentials_host_id_.load() == kHostId; }));

    const SecureString password = lastPassword();
    ASSERT_FALSE(password.isEmpty());

    sendConnectionOffer();

    ClientPeer client;
    connectClientPeer(&client, '#' + hostIdToString(kHostId), password,
                      proto::peer::SESSION_TYPE_DESKTOP);
    ASSERT_TRUE(waitFor([&]() { return client.ready.load(); }));

    SecureByteArray seed;
    host_worker_->invoke([&]() { seed = host_worker_->database().mlkemSeed(); });

    const MlkemKeyPair host_keys = MlkemKeyPair::fromSeed(seed);
    ASSERT_TRUE(host_keys.isValid());

    std::string public_key;
    stand_worker_->invoke([&]() { public_key = client.channel->peerMlkemPublicKey(); });
    EXPECT_EQ(public_key, host_keys.publicKey().toStdString());

    closeClientPeer(&client);
}
