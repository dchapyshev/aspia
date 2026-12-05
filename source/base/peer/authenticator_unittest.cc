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

#include <QCoreApplication>

#include <gtest/gtest.h>

#include <functional>
#include <optional>

#include "base/serialization.h"
#include "base/time_types.h"
#include "base/crypto/big_num.h"
#include "base/crypto/generic_hash.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/random.h"
#include "base/crypto/secure_byte_array.h"
#include "base/crypto/srp_math.h"
#include "base/crypto/x25519_key_pair.h"
#include "base/peer/client_authenticator.h"
#include "base/peer/server_authenticator.h"
#include "proto/key_exchange.h"

namespace {

const char kUserName[] = "operator";
const char kPassword[] = "Password1234!";
constexpr quint32 kSessionType = 1;

class TestUserList final : public UserList
{
public:
    // UserList implementation.
    User find(const QString& username) const final
    {
        if (username.compare(user_.name, Qt::CaseInsensitive) != 0)
            return User::kInvalidUser;
        return user_;
    }

    QByteArray seedKey() const final { return seed_key_; }
    void setSeedKey(const QByteArray& seed_key) final { seed_key_ = seed_key; }

    void setUser(const User& user) { user_ = user; }

private:
    User user_;
    QByteArray seed_key_ = QByteArrayLiteral("seed-key-for-tests");
};

// The client sends ClientHello, SrpIdentify, SrpClientKeyExchange and SessionResponse in this order.
constexpr int kClientHello = 0;
constexpr int kClientKeyExchange = 2;

// The server sends ServerHello, SrpServerKeyExchange and SessionChallenge in this order.
constexpr int kServerHello = 0;
constexpr int kSessionChallenge = 2;

// Without SRP the server sends ServerHello and SessionChallenge.
constexpr int kAnonymousSessionChallenge = 1;

// A ClientHello the way a client before the ML-KEM handshake sends it.
void stripClientHello(QByteArray* message)
{
    proto::key_exchange::ClientHello client_hello;
    ASSERT_TRUE(parse(*message, &client_hello));

    client_hello.clear_handshake_version();
    client_hello.clear_mlkem_public_key();

    *message = serialize(client_hello);
}

void setOldVersion(proto::peer::Version* version)
{
    version->set_major(3);
    version->set_minor(6);
    version->set_patch(1);
}

} // namespace

// A client and a server authenticator talk to each other in memory, without channels and without
// encryption. Messages go through a queued connection, because an authenticator sends a message
// before it moves to the state that reads the answer.
class AuthenticatorTest : public testing::Test
{
protected:
    enum class Proof { VALID, DAMAGED, ABSENT };

    void SetUp() override
    {
        User user = User::create(QLatin1String(kUserName), SecureString(QLatin1String(kPassword)));
        user.sessions = kSessionType;
        user.flags = User::ENABLED;

        SharedPointer<TestUserList> user_list(new TestUserList());
        user_list->setUser(user);

        client_.setIdentify(proto::key_exchange::IDENTIFY_SRP);
        client_.setUserName(QLatin1String(kUserName));
        client_.setPassword(SecureString(QLatin1String(kPassword)));
        client_.setSessionType(kSessionType);
        client_.setMinimumHandshakeVersion(proto::key_exchange::HANDSHAKE_VERSION_0);

        server_.setUserList(user_list);
        server_.setMinimumHandshakeVersion(proto::key_exchange::HANDSHAKE_VERSION_0);

        QObject::connect(&client_, &Authenticator::sig_outgoingMessage, &server_,
                         [this](const QByteArray& message, bool /* encrypted */)
        {
            QByteArray buffer(message);
            if (from_client_)
                from_client_(client_messages_, &buffer);
            ++client_messages_;
            server_.onIncomingMessage(buffer);
        }, Qt::QueuedConnection);

        QObject::connect(&server_, &Authenticator::sig_outgoingMessage, &client_,
                         [this](const QByteArray& message, bool /* encrypted */)
        {
            QByteArray buffer(message);
            if (from_server_)
                from_server_(server_messages_, &buffer);
            ++server_messages_;
            client_.onIncomingMessage(buffer);
        }, Qt::QueuedConnection);

        QObject::connect(&client_, &Authenticator::sig_finished, &client_,
                         [this](Authenticator::ErrorCode error_code) { client_result_ = error_code; });

        QObject::connect(&server_, &Authenticator::sig_finished, &server_,
                         [this](Authenticator::ErrorCode error_code) { server_result_ = error_code; });
    }

    // Starts both ends and runs the event loop until |done| holds or the wait runs out.
    [[nodiscard]] bool run(const std::function<bool()>& done)
    {
        server_.start();
        client_.start();
        return wait(done);
    }

    // Runs the event loop until |done| holds or the wait runs out.
    [[nodiscard]] static bool wait(const std::function<bool()>& done)
    {
        const TimePoint deadline = Clock::now() + Seconds(30);
        while (!done() && Clock::now() < deadline)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);

        return done();
    }

    // The messages here go without encryption, so a success alone does not show that the ends
    // agreed on the keys. Each end must encrypt with the key and IV the other one decrypts with.
    void expectSameSessionKeys() const
    {
        const SecureByteArray client_to_server = client_.sessionKey(Authenticator::Direction::ENCRYPT);
        const SecureByteArray server_to_client = server_.sessionKey(Authenticator::Direction::ENCRYPT);

        EXPECT_FALSE(client_to_server.isEmpty());
        EXPECT_FALSE(server_to_client.isEmpty());
        EXPECT_TRUE(client_to_server == server_.sessionKey(Authenticator::Direction::DECRYPT));
        EXPECT_TRUE(server_to_client == client_.sessionKey(Authenticator::Direction::DECRYPT));

        EXPECT_EQ(client_.iv(Authenticator::Direction::ENCRYPT),
                  server_.iv(Authenticator::Direction::DECRYPT));
        EXPECT_EQ(server_.iv(Authenticator::Direction::ENCRYPT),
                  client_.iv(Authenticator::Direction::DECRYPT));
    }

    // Plays a client of the current version by hand up to SessionChallenge. The client knows the
    // password, and |proof| tells what it shows the server of that. Returns the key such a client
    // derives for the messages of the server.
    void handshakeByHand(Proof proof, SecureByteArray* server_to_client)
    {
        QList<QByteArray> server_messages;
        from_server_ = [&server_messages](int /* index */, QByteArray* message)
        {
            server_messages.append(*message);
        };

        X25519KeyPair x25519_keys = X25519KeyPair::create();
        ASSERT_TRUE(x25519_keys.isValid());

        MlkemKeyPair mlkem_keys = MlkemKeyPair::create();
        ASSERT_TRUE(mlkem_keys.isValid());

        proto::key_exchange::ClientHello client_hello;
        client_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
        client_hello.set_identify(proto::key_exchange::IDENTIFY_SRP);
        client_hello.set_x25519_public_key(x25519_keys.publicKey().toStdString());
        client_hello.set_iv(QByteArray(12, 'c').toStdString());
        client_hello.set_handshake_version(proto::key_exchange::HANDSHAKE_VERSION_1);
        client_hello.set_mlkem_public_key(mlkem_keys.publicKey().toStdString());
        const QByteArray client_hello_message = serialize(client_hello);

        server_.start();
        server_.onIncomingMessage(client_hello_message);
        ASSERT_TRUE(wait([&server_messages]() { return server_messages.size() == 1; }));

        proto::key_exchange::ServerHello server_hello;
        ASSERT_TRUE(parse(server_messages[0], &server_hello));

        const QByteArray server_x25519_key =
            QByteArray::fromStdString(server_hello.x25519_public_key());
        const QByteArray mlkem_ciphertext =
            QByteArray::fromStdString(server_hello.mlkem_ciphertext());

        GenericHash transcript(GenericHash::SHA256);
        transcript.addData(client_hello_message);
        transcript.addData(x25519_keys.sessionKey(server_x25519_key));
        transcript.addData(mlkem_keys.decapsulate(mlkem_ciphertext));
        transcript.addData(server_messages[0]);

        proto::key_exchange::SrpIdentify identify;
        identify.set_username(kUserName);
        const QByteArray identify_message = serialize(identify);
        transcript.addData(identify_message);

        server_.onIncomingMessage(identify_message);
        ASSERT_TRUE(wait([&server_messages]() { return server_messages.size() == 2; }));
        transcript.addData(server_messages[1]);

        proto::key_exchange::SrpServerKeyExchange server_key_exchange;
        ASSERT_TRUE(parse(server_messages[1], &server_key_exchange));

        const BigNum N = BigNum::fromStdString(server_key_exchange.number());
        const BigNum g = BigNum::fromStdString(server_key_exchange.generator());
        const BigNum s = BigNum::fromStdString(server_key_exchange.salt());
        const BigNum B = BigNum::fromStdString(server_key_exchange.b());
        const BigNum a = BigNum::fromByteArray(Random::byteArray(128));
        const BigNum A = SrpMath::calc_A(a, N, g);
        const BigNum u = SrpMath::calc_u(A, B, N);
        const BigNum x =
            SrpMath::calc_x(s, QLatin1String(kUserName), SecureString(QLatin1String(kPassword)));
        const BigNum srp_key = SrpMath::calcClientKey(N, B, g, x, a, u);
        ASSERT_TRUE(srp_key.isValid());

        proto::key_exchange::SrpClientKeyExchange client_key_exchange;
        client_key_exchange.set_a(A.toStdString());
        client_key_exchange.set_iv(QByteArray(12, 'k').toStdString());

        if (proof != Proof::ABSENT)
        {
            GenericHash hash(GenericHash::SHA256);
            hash.addData(transcript.result());
            hash.addData(client_key_exchange.a());
            hash.addData(srp_key.toByteArray());
            hash.addData(QByteArrayLiteral("aspia/v1/srp-proof"));

            QByteArray value = hash.result();
            if (proof == Proof::DAMAGED)
                value[0] = static_cast<char>(value[0] ^ 1);

            client_key_exchange.set_proof(value.toStdString());
        }

        const QByteArray client_key_exchange_message = serialize(client_key_exchange);
        transcript.addData(client_key_exchange_message);
        transcript.addData(srp_key.toByteArray());

        server_.onIncomingMessage(client_key_exchange_message);
        ASSERT_TRUE(wait([&server_messages]() { return server_messages.size() == 3; }));

        GenericHash key(GenericHash::SHA256);
        key.addData(transcript.result());
        key.addData(QByteArrayLiteral("aspia/v1/s2c"));

        *server_to_client = SecureByteArray(key.result());
    }

    ClientAuthenticator client_;
    ServerAuthenticator server_;

    // Each may change a message on its way, which is how a test makes one end look like a peer of
    // an older version. The first argument is the number of the message from that end.
    std::function<void(int, QByteArray*)> from_client_;
    std::function<void(int, QByteArray*)> from_server_;

    int client_messages_ = 0;
    int server_messages_ = 0;

    std::optional<Authenticator::ErrorCode> client_result_;
    std::optional<Authenticator::ErrorCode> server_result_;
};

//--------------------------------------------------------------------------------------------------
// Two ends of the current version go through SRP with the ML-KEM secret and agree on the keys.
TEST_F(AuthenticatorTest, SrpHandshakeSucceeds)
{
    from_server_ = [](int index, QByteArray* message)
    {
        if (index != kServerHello)
            return;

        proto::key_exchange::ServerHello server_hello;
        ASSERT_TRUE(parse(*message, &server_hello));
        EXPECT_EQ(server_hello.handshake_version(), proto::key_exchange::HANDSHAKE_VERSION_1);
        EXPECT_EQ(server_hello.mlkem_ciphertext().size(), 1568u);
    };

    from_client_ = [](int index, QByteArray* message)
    {
        if (index != kClientKeyExchange)
            return;

        proto::key_exchange::SrpClientKeyExchange client_key_exchange;
        ASSERT_TRUE(parse(*message, &client_key_exchange));
        EXPECT_EQ(client_key_exchange.proof().size(), 32u);
    };

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::SUCCESS);
    expectSameSessionKeys();
}

//--------------------------------------------------------------------------------------------------
// The ends of a client with a wrong password never come to the same keys.
TEST_F(AuthenticatorTest, WrongPasswordDoesNotAgreeOnTheKeys)
{
    client_.setPassword(SecureString(QLatin1String("WrongPassword!")));

    ASSERT_TRUE(run([this]() { return server_messages_ > kSessionChallenge; }));

    const SecureByteArray server_to_client = server_.sessionKey(Authenticator::Direction::ENCRYPT);
    EXPECT_FALSE(server_to_client.isEmpty());
    EXPECT_FALSE(server_to_client == client_.sessionKey(Authenticator::Direction::DECRYPT));
}

//--------------------------------------------------------------------------------------------------
// A client that proves it has the SRP key gets SessionChallenge under the key derived from it.
TEST_F(AuthenticatorTest, SrpProofOpensTheSrpKey)
{
    SecureByteArray server_to_client;
    ASSERT_NO_FATAL_FAILURE(handshakeByHand(Proof::VALID, &server_to_client));

    EXPECT_TRUE(server_to_client == server_.sessionKey(Authenticator::Direction::ENCRYPT));
}

//--------------------------------------------------------------------------------------------------
// Without the proof the server must not send anything under the SRP key, or the client could try
// passwords against that message on its own. Even the right password does not open it then.
TEST_F(AuthenticatorTest, SrpKeyIsNotUsedWithoutTheProof)
{
    SecureByteArray server_to_client;
    ASSERT_NO_FATAL_FAILURE(handshakeByHand(Proof::ABSENT, &server_to_client));

    EXPECT_FALSE(server_.sessionKey(Authenticator::Direction::ENCRYPT).isEmpty());
    EXPECT_FALSE(server_to_client == server_.sessionKey(Authenticator::Direction::ENCRYPT));
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, SrpKeyIsNotUsedWithADamagedProof)
{
    SecureByteArray server_to_client;
    ASSERT_NO_FATAL_FAILURE(handshakeByHand(Proof::DAMAGED, &server_to_client));

    EXPECT_FALSE(server_.sessionKey(Authenticator::Direction::ENCRYPT).isEmpty());
    EXPECT_FALSE(server_to_client == server_.sessionKey(Authenticator::Direction::ENCRYPT));
}

//--------------------------------------------------------------------------------------------------
// The client drops a legacy handshake with a server that reports a version with ML-KEM.
TEST_F(AuthenticatorTest, LegacyHandshakeFromANewServerIsRefusedByTheClient)
{
    X25519KeyPair server_keys = X25519KeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setPrivateKey(server_keys.privateKey()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_client_ = [](int index, QByteArray* message)
    {
        if (index == kClientHello)
            stripClientHello(message);
    };

    ASSERT_TRUE(run([this]() { return client_result_.has_value(); }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
    EXPECT_FALSE(server_result_.has_value());
}

//--------------------------------------------------------------------------------------------------
// The server drops a legacy handshake with a client that reports a version with ML-KEM.
TEST_F(AuthenticatorTest, LegacyHandshakeFromANewClientIsRefusedByTheServer)
{
    X25519KeyPair server_keys = X25519KeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setPrivateKey(server_keys.privateKey()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_client_ = [](int index, QByteArray* message)
    {
        if (index == kClientHello)
            stripClientHello(message);
    };

    from_server_ = [](int index, QByteArray* message)
    {
        if (index != kAnonymousSessionChallenge)
            return;

        proto::key_exchange::SessionChallenge challenge;
        ASSERT_TRUE(parse(*message, &challenge));
        setOldVersion(challenge.mutable_version());
        *message = serialize(challenge);
    };

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
}

//--------------------------------------------------------------------------------------------------
// SRP of handshake version 0 carries no proof of the password, so the server refuses it at
// ClientHello even where it accepts that version.
TEST_F(AuthenticatorTest, SrpOfVersionZeroIsRefused)
{
    from_client_ = [](int index, QByteArray* message)
    {
        if (index == kClientHello)
            stripClientHello(message);
    };

    ASSERT_TRUE(run([this]() { return server_result_.has_value(); }));
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
    EXPECT_EQ(server_messages_, 0);
}

//--------------------------------------------------------------------------------------------------
// A host before the ML-KEM handshake talks to a router that has both keys. The host side is built
// here the way 3.6 builds it, and the router must arrive at the keys the host derives.
TEST_F(AuthenticatorTest, LegacyHostAgreesOnTheKeys)
{
    X25519KeyPair router_keys = X25519KeyPair::create();
    ASSERT_TRUE(router_keys.isValid());

    MlkemKeyPair router_mlkem_keys = MlkemKeyPair::create();
    ASSERT_TRUE(router_mlkem_keys.isValid());

    ASSERT_TRUE(server_.setPrivateKey(router_keys.privateKey()));
    ASSERT_TRUE(server_.setMlkemSeed(router_mlkem_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    X25519KeyPair host_keys = X25519KeyPair::create();
    ASSERT_TRUE(host_keys.isValid());

    const SecureByteArray x25519_secret = host_keys.sessionKey(router_keys.publicKey());
    ASSERT_FALSE(x25519_secret.isEmpty());

    const QByteArray host_iv(12, 'i');

    proto::key_exchange::ClientHello client_hello;
    client_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    client_hello.set_identify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_hello.set_x25519_public_key(host_keys.publicKey().toStdString());
    client_hello.set_iv(host_iv.toStdString());
    const QByteArray client_hello_message = serialize(client_hello);

    QByteArray server_hello_message;
    from_server_ = [&server_hello_message](int index, QByteArray* message)
    {
        if (index == kServerHello)
            server_hello_message = *message;
    };

    server_.start();
    server_.onIncomingMessage(client_hello_message);
    ASSERT_TRUE(wait([this]() { return server_messages_ >= 2; }));

    proto::key_exchange::ServerHello server_hello;
    ASSERT_TRUE(parse(server_hello_message, &server_hello));
    EXPECT_EQ(server_hello.handshake_version(), proto::key_exchange::HANDSHAKE_VERSION_0);
    EXPECT_TRUE(server_hello.mlkem_ciphertext().empty());

    proto::key_exchange::SessionResponse response;
    response.set_session_type(kSessionType);
    setOldVersion(response.mutable_version());
    response.set_os_name("Windows");
    response.set_computer_name("host");
    response.set_arch("x86_64");
    response.set_cpu_cores(4);

    server_.onIncomingMessage(serialize(response));
    ASSERT_TRUE(wait([this]() { return server_result_.has_value(); }));
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::SUCCESS);

    // 3.6 hashes the secret, its ClientHello and the ServerHello, then adds the label of a direction.
    GenericHash transcript(GenericHash::SHA256);
    transcript.addData(x25519_secret);
    transcript.addData(client_hello_message);
    transcript.addData(server_hello_message);

    GenericHash host_to_router(GenericHash::SHA256);
    host_to_router.addData(transcript.result());
    host_to_router.addData(QByteArrayLiteral("aspia/v1/c2s"));

    GenericHash router_to_host(GenericHash::SHA256);
    router_to_host.addData(transcript.result());
    router_to_host.addData(QByteArrayLiteral("aspia/v1/s2c"));

    EXPECT_TRUE(SecureByteArray(host_to_router.result()) ==
                server_.sessionKey(Authenticator::Direction::DECRYPT));
    EXPECT_TRUE(SecureByteArray(router_to_host.result()) ==
                server_.sessionKey(Authenticator::Direction::ENCRYPT));
    EXPECT_EQ(server_.iv(Authenticator::Direction::DECRYPT), host_iv);
    EXPECT_EQ(server_.iv(Authenticator::Direction::ENCRYPT), QByteArray::fromStdString(server_hello.iv()));
}

//--------------------------------------------------------------------------------------------------
// A client connects over SRP to a host before the ML-KEM handshake. The host side is built here the
// way 3.6 builds it, and the client must arrive at the keys the host derives.
TEST_F(AuthenticatorTest, LegacyHostAgreesOnTheKeysOverSrp)
{
    QList<QByteArray> client_messages;
    from_client_ = [&client_messages](int /* index */, QByteArray* message)
    {
        client_messages.append(*message);
    };

    client_.start();
    ASSERT_TRUE(wait([&client_messages]() { return client_messages.size() == 1; }));

    proto::key_exchange::ClientHello client_hello;
    ASSERT_TRUE(parse(client_messages[0], &client_hello));

    // 3.6 hashes the ClientHello, the X25519 secret and its ServerHello.
    GenericHash transcript(GenericHash::SHA256);
    transcript.addData(client_messages[0]);

    X25519KeyPair host_keys = X25519KeyPair::create();
    ASSERT_TRUE(host_keys.isValid());

    const SecureByteArray x25519_secret =
        host_keys.sessionKey(QByteArray::fromStdString(client_hello.x25519_public_key()));
    ASSERT_FALSE(x25519_secret.isEmpty());
    transcript.addData(x25519_secret);

    proto::key_exchange::ServerHello server_hello;
    server_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    server_hello.set_iv(QByteArray(12, 'h').toStdString());
    server_hello.set_x25519_public_key(host_keys.publicKey().toStdString());
    const QByteArray server_hello_message = serialize(server_hello);
    transcript.addData(server_hello_message);

    client_.onIncomingMessage(server_hello_message);
    ASSERT_TRUE(wait([&client_messages]() { return client_messages.size() == 2; }));

    // Then SrpIdentify, SrpServerKeyExchange, SrpClientKeyExchange and the SRP key.
    transcript.addData(client_messages[1]);

    const User user = User::create(QLatin1String(kUserName), SecureString(QLatin1String(kPassword)));
    ASSERT_TRUE(user.isValid());

    const std::optional<SrpMath::NgPair> Ng_pair = SrpMath::pairByGroup(user.group);
    ASSERT_TRUE(Ng_pair.has_value());

    const BigNum N = BigNum::fromStdString(Ng_pair->first);
    const BigNum g = BigNum::fromStdString(Ng_pair->second);
    const BigNum v = BigNum::fromByteArray(user.verifier);
    const BigNum b = BigNum::fromByteArray(Random::byteArray(128));
    const BigNum B = SrpMath::calc_B(b, N, g, v);
    ASSERT_TRUE(B.isValid());

    const QByteArray host_iv(12, 's');

    proto::key_exchange::SrpServerKeyExchange server_key_exchange;
    server_key_exchange.set_number(N.toStdString());
    server_key_exchange.set_generator(g.toStdString());
    server_key_exchange.set_salt(BigNum::fromByteArray(user.salt).toStdString());
    server_key_exchange.set_b(B.toStdString());
    server_key_exchange.set_iv(host_iv.toStdString());
    const QByteArray server_key_exchange_message = serialize(server_key_exchange);
    transcript.addData(server_key_exchange_message);

    client_.onIncomingMessage(server_key_exchange_message);
    ASSERT_TRUE(wait([&client_messages]() { return client_messages.size() == 3; }));
    transcript.addData(client_messages[2]);

    proto::key_exchange::SrpClientKeyExchange client_key_exchange;
    ASSERT_TRUE(parse(client_messages[2], &client_key_exchange));
    EXPECT_TRUE(client_key_exchange.proof().empty());

    const BigNum A = BigNum::fromStdString(client_key_exchange.a());
    const BigNum u = SrpMath::calc_u(A, B, N);
    const BigNum srp_key = SrpMath::calcServerKey(A, v, u, b, N);
    ASSERT_TRUE(srp_key.isValid());
    transcript.addData(srp_key.toByteArray());

    proto::key_exchange::SessionChallenge challenge;
    challenge.set_session_types(kSessionType);
    setOldVersion(challenge.mutable_version());
    challenge.set_os_name("Windows");
    challenge.set_computer_name("host");
    challenge.set_arch("x86_64");
    challenge.set_cpu_cores(4);

    client_.onIncomingMessage(serialize(challenge));
    ASSERT_TRUE(wait([this]() { return client_result_.has_value(); }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);

    GenericHash client_to_host(GenericHash::SHA256);
    client_to_host.addData(transcript.result());
    client_to_host.addData(QByteArrayLiteral("aspia/v1/c2s"));

    GenericHash host_to_client(GenericHash::SHA256);
    host_to_client.addData(transcript.result());
    host_to_client.addData(QByteArrayLiteral("aspia/v1/s2c"));

    EXPECT_TRUE(SecureByteArray(client_to_host.result()) ==
                client_.sessionKey(Authenticator::Direction::ENCRYPT));
    EXPECT_TRUE(SecureByteArray(host_to_client.result()) ==
                client_.sessionKey(Authenticator::Direction::DECRYPT));
    EXPECT_EQ(client_.iv(Authenticator::Direction::ENCRYPT),
              QByteArray::fromStdString(client_key_exchange.iv()));
    EXPECT_EQ(client_.iv(Authenticator::Direction::DECRYPT), host_iv);
}

//--------------------------------------------------------------------------------------------------
// The long-term ML-KEM key authenticates the server, ephemeral X25519 goes into the keys too.
TEST_F(AuthenticatorTest, AnonymousMlkemHandshakeSucceeds)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_client_ = [](int index, QByteArray* message)
    {
        if (index != kClientHello)
            return;

        proto::key_exchange::ClientHello client_hello;
        ASSERT_TRUE(parse(*message, &client_hello));
        EXPECT_EQ(client_hello.x25519_public_key().size(), 32u);
        EXPECT_EQ(client_hello.mlkem_ciphertext().size(), 1568u);
    };

    from_server_ = [](int index, QByteArray* message)
    {
        if (index != kServerHello)
            return;

        proto::key_exchange::ServerHello server_hello;
        ASSERT_TRUE(parse(*message, &server_hello));
        EXPECT_EQ(server_hello.x25519_public_key().size(), 32u);
    };

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::SUCCESS);
    expectSameSessionKeys();
}

//--------------------------------------------------------------------------------------------------
// The client side of ANONYMOUS_V1 is built here by hand, and the server must arrive at the keys it
// derives from both ML-KEM secrets and the ephemeral X25519 one.
TEST_F(AuthenticatorTest, AnonymousMlkemKeysCoverAllSecrets)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    X25519KeyPair x25519_keys = X25519KeyPair::create();
    ASSERT_TRUE(x25519_keys.isValid());

    MlkemKeyPair mlkem_keys = MlkemKeyPair::create();
    ASSERT_TRUE(mlkem_keys.isValid());

    QByteArray static_ciphertext;
    const SecureByteArray static_secret =
        MlkemKeyPair::encapsulate(server_keys.publicKey(), &static_ciphertext);
    ASSERT_FALSE(static_secret.isEmpty());

    proto::key_exchange::ClientHello client_hello;
    client_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    client_hello.set_identify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_hello.set_x25519_public_key(x25519_keys.publicKey().toStdString());
    client_hello.set_iv(QByteArray(12, 'c').toStdString());
    client_hello.set_handshake_version(proto::key_exchange::HANDSHAKE_VERSION_1);
    client_hello.set_mlkem_public_key(mlkem_keys.publicKey().toStdString());
    client_hello.set_mlkem_ciphertext(static_ciphertext.toStdString());
    const QByteArray client_hello_message = serialize(client_hello);

    QByteArray server_hello_message;
    from_server_ = [&server_hello_message](int index, QByteArray* message)
    {
        if (index == kServerHello)
            server_hello_message = *message;
    };

    server_.start();
    server_.onIncomingMessage(client_hello_message);
    ASSERT_TRUE(wait([this]() { return server_messages_ >= 2; }));

    proto::key_exchange::ServerHello server_hello;
    ASSERT_TRUE(parse(server_hello_message, &server_hello));

    const SecureByteArray x25519_secret =
        x25519_keys.sessionKey(QByteArray::fromStdString(server_hello.x25519_public_key()));
    ASSERT_FALSE(x25519_secret.isEmpty());

    const SecureByteArray mlkem_secret =
        mlkem_keys.decapsulate(QByteArray::fromStdString(server_hello.mlkem_ciphertext()));
    ASSERT_FALSE(mlkem_secret.isEmpty());

    GenericHash transcript(GenericHash::SHA256);
    transcript.addData(static_secret);
    transcript.addData(client_hello_message);
    transcript.addData(x25519_secret);
    transcript.addData(mlkem_secret);
    transcript.addData(server_hello_message);

    GenericHash client_to_server(GenericHash::SHA256);
    client_to_server.addData(transcript.result());
    client_to_server.addData(QByteArrayLiteral("aspia/v1/c2s"));

    GenericHash server_to_client(GenericHash::SHA256);
    server_to_client.addData(transcript.result());
    server_to_client.addData(QByteArrayLiteral("aspia/v1/s2c"));

    EXPECT_TRUE(SecureByteArray(client_to_server.result()) ==
                server_.sessionKey(Authenticator::Direction::DECRYPT));
    EXPECT_TRUE(SecureByteArray(server_to_client.result()) ==
                server_.sessionKey(Authenticator::Direction::ENCRYPT));
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, AnonymousMlkemWithoutTheCiphertextIsRefused)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_client_ = [](int index, QByteArray* message)
    {
        if (index != kClientHello)
            return;

        proto::key_exchange::ClientHello client_hello;
        ASSERT_TRUE(parse(*message, &client_hello));
        client_hello.clear_mlkem_ciphertext();
        *message = serialize(client_hello);
    };

    ASSERT_TRUE(run([this]() { return server_result_.has_value(); }));
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, AnonymousMlkemWithATruncatedCiphertextIsRefused)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_client_ = [](int index, QByteArray* message)
    {
        if (index != kClientHello)
            return;

        proto::key_exchange::ClientHello client_hello;
        ASSERT_TRUE(parse(*message, &client_hello));
        client_hello.mutable_mlkem_ciphertext()->pop_back();
        *message = serialize(client_hello);
    };

    ASSERT_TRUE(run([this]() { return server_result_.has_value(); }));
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, AnonymousMlkemWithoutTheClientX25519KeyIsRefused)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_client_ = [](int index, QByteArray* message)
    {
        if (index != kClientHello)
            return;

        proto::key_exchange::ClientHello client_hello;
        ASSERT_TRUE(parse(*message, &client_hello));
        client_hello.clear_x25519_public_key();
        *message = serialize(client_hello);
    };

    ASSERT_TRUE(run([this]() { return server_result_.has_value(); }));
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, AnonymousMlkemWithoutTheServerX25519KeyIsRefused)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_server_ = [](int index, QByteArray* message)
    {
        if (index != kServerHello)
            return;

        proto::key_exchange::ServerHello server_hello;
        ASSERT_TRUE(parse(*message, &server_hello));
        server_hello.clear_x25519_public_key();
        *message = serialize(server_hello);
    };

    ASSERT_TRUE(run([this]() { return client_result_.has_value(); }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
}

//--------------------------------------------------------------------------------------------------
// ANONYMOUS_V1 appeared with handshake version 1, a ClientHello of version 0 cannot carry it.
TEST_F(AuthenticatorTest, AnonymousMlkemOfVersionZeroIsRefused)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_client_ = [](int index, QByteArray* message)
    {
        if (index == kClientHello)
            stripClientHello(message);
    };

    ASSERT_TRUE(run([this]() { return server_result_.has_value(); }));
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
}

//--------------------------------------------------------------------------------------------------
// A server without the ML-KEM key cannot serve ANONYMOUS_V1.
TEST_F(AuthenticatorTest, AnonymousMlkemIsRefusedWithoutTheMlkemKey)
{
    X25519KeyPair server_keys = X25519KeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(MlkemKeyPair::create().publicKey());

    ASSERT_TRUE(server_.setPrivateKey(server_keys.privateKey()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    ASSERT_TRUE(run([this]() { return server_result_.has_value(); }));
    EXPECT_NE(*server_result_, Authenticator::ErrorCode::SUCCESS);
}

//--------------------------------------------------------------------------------------------------
// A server with the ML-KEM key only, as one created by --create-config, refuses the X25519 one.
TEST_F(AuthenticatorTest, AnonymousIsRefusedWithoutTheX25519Key)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_.setPeerPublicKey(X25519KeyPair::create().publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    ASSERT_TRUE(run([this]() { return server_result_.has_value(); }));
    EXPECT_NE(*server_result_, Authenticator::ErrorCode::SUCCESS);
}

//--------------------------------------------------------------------------------------------------
// A server that has an ML-KEM key hands it to a client that authenticated it with the X25519 one.
TEST_F(AuthenticatorTest, AnonymousV0GetsTheMlkemKey)
{
    X25519KeyPair x25519_keys = X25519KeyPair::create();
    ASSERT_TRUE(x25519_keys.isValid());

    MlkemKeyPair mlkem_keys = MlkemKeyPair::create();
    ASSERT_TRUE(mlkem_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_.setPeerPublicKey(x25519_keys.publicKey());

    ASSERT_TRUE(server_.setPrivateKey(x25519_keys.privateKey()));
    ASSERT_TRUE(server_.setMlkemSeed(mlkem_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(client_.peerMlkemPublicKey(), mlkem_keys.publicKey().toStdString());
    expectSameSessionKeys();
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, AnonymousV1DoesNotGetTheMlkemKeyAgain)
{
    MlkemKeyPair mlkem_keys = MlkemKeyPair::create();
    ASSERT_TRUE(mlkem_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(mlkem_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(mlkem_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    QList<QByteArray> server_messages;
    from_server_ = [&server_messages](int /* index */, QByteArray* message)
    {
        server_messages.append(*message);
    };

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::SUCCESS);
    expectSameSessionKeys();

    ASSERT_EQ(server_messages.size(), kAnonymousSessionChallenge + 1);

    proto::key_exchange::SessionChallenge challenge;
    ASSERT_TRUE(parse(server_messages[kAnonymousSessionChallenge], &challenge));
    EXPECT_EQ(challenge.session_types(), kSessionType);
    EXPECT_TRUE(challenge.mlkem_public_key().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, SrpClientGetsTheMlkemKey)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());
    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));

    std::string client_hello_iv;
    from_client_ = [&client_hello_iv](int index, QByteArray* message)
    {
        if (index != kClientHello)
            return;

        proto::key_exchange::ClientHello client_hello;
        ASSERT_TRUE(parse(*message, &client_hello));
        client_hello_iv = client_hello.iv();
    };

    std::string public_key_hash;
    from_server_ = [&public_key_hash](int index, QByteArray* message)
    {
        if (index != kServerHello)
            return;

        proto::key_exchange::ServerHello server_hello;
        ASSERT_TRUE(parse(*message, &server_hello));
        public_key_hash = server_hello.mlkem_public_key_hash();
    };

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::SUCCESS);
    expectSameSessionKeys();

    EXPECT_EQ(client_.peerMlkemPublicKey(), server_keys.publicKey().toStdString());
    GenericHash expected_hash(GenericHash::SHA256);
    expected_hash.addData(server_keys.publicKey());
    expected_hash.addData(QByteArray::fromStdString(client_hello_iv));
    EXPECT_EQ(public_key_hash, expected_hash.result().toStdString());
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, SrpWithTheKeptMlkemKeySucceeds)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());
    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));

    client_.setPeerPublicKey(server_keys.publicKey());

    from_client_ = [](int index, QByteArray* message)
    {
        if (index != kClientHello)
            return;

        proto::key_exchange::ClientHello client_hello;
        ASSERT_TRUE(parse(*message, &client_hello));
        EXPECT_EQ(client_hello.mlkem_ciphertext().size(), 1568u);
    };

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_EQ(*server_result_, Authenticator::ErrorCode::SUCCESS);
    expectSameSessionKeys();
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, ChangedMlkemKeyIsReported)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());
    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));

    client_.setPeerPublicKey(MlkemKeyPair::create().publicKey());

    ASSERT_TRUE(run([this]() { return client_result_.has_value(); }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::KEY_CHANGED);
    EXPECT_EQ(client_messages_, 1);
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, ServerWithoutTheKeptMlkemKeyIsReported)
{
    client_.setPeerPublicKey(MlkemKeyPair::create().publicKey());

    ASSERT_TRUE(run([this]() { return client_result_.has_value(); }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::KEY_CHANGED);
    EXPECT_EQ(client_messages_, 1);
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, SrpKeysCoverTheKeptMlkemKey)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());
    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));

    X25519KeyPair x25519_keys = X25519KeyPair::create();
    ASSERT_TRUE(x25519_keys.isValid());

    MlkemKeyPair mlkem_keys = MlkemKeyPair::create();
    ASSERT_TRUE(mlkem_keys.isValid());

    QByteArray static_ciphertext;
    const SecureByteArray static_secret =
        MlkemKeyPair::encapsulate(server_keys.publicKey(), &static_ciphertext);
    ASSERT_FALSE(static_secret.isEmpty());

    proto::key_exchange::ClientHello client_hello;
    client_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    client_hello.set_identify(proto::key_exchange::IDENTIFY_SRP);
    client_hello.set_x25519_public_key(x25519_keys.publicKey().toStdString());
    client_hello.set_iv(QByteArray(12, 'c').toStdString());
    client_hello.set_handshake_version(proto::key_exchange::HANDSHAKE_VERSION_1);
    client_hello.set_mlkem_public_key(mlkem_keys.publicKey().toStdString());
    client_hello.set_mlkem_ciphertext(static_ciphertext.toStdString());
    const QByteArray client_hello_message = serialize(client_hello);

    QByteArray server_hello_message;
    from_server_ = [&server_hello_message](int index, QByteArray* message)
    {
        if (index == kServerHello)
            server_hello_message = *message;
    };

    server_.start();
    server_.onIncomingMessage(client_hello_message);
    ASSERT_TRUE(wait([this]() { return server_messages_ >= 1; }));

    proto::key_exchange::ServerHello server_hello;
    ASSERT_TRUE(parse(server_hello_message, &server_hello));

    const SecureByteArray x25519_secret =
        x25519_keys.sessionKey(QByteArray::fromStdString(server_hello.x25519_public_key()));
    ASSERT_FALSE(x25519_secret.isEmpty());

    const SecureByteArray mlkem_secret =
        mlkem_keys.decapsulate(QByteArray::fromStdString(server_hello.mlkem_ciphertext()));
    ASSERT_FALSE(mlkem_secret.isEmpty());

    GenericHash transcript(GenericHash::SHA256);
    transcript.addData(static_secret);
    transcript.addData(client_hello_message);
    transcript.addData(x25519_secret);
    transcript.addData(mlkem_secret);
    transcript.addData(server_hello_message);

    GenericHash client_to_server(GenericHash::SHA256);
    client_to_server.addData(transcript.result());
    client_to_server.addData(QByteArrayLiteral("aspia/v1/c2s"));

    GenericHash server_to_client(GenericHash::SHA256);
    server_to_client.addData(transcript.result());
    server_to_client.addData(QByteArrayLiteral("aspia/v1/s2c"));

    EXPECT_TRUE(SecureByteArray(client_to_server.result()) ==
                server_.sessionKey(Authenticator::Direction::DECRYPT));
    EXPECT_TRUE(SecureByteArray(server_to_client.result()) ==
                server_.sessionKey(Authenticator::Direction::ENCRYPT));
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, AnonymousV1ClientTakesNoMlkemKey)
{
    MlkemKeyPair server_keys = MlkemKeyPair::create();
    ASSERT_TRUE(server_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    client_.setPeerPublicKey(server_keys.publicKey());

    ASSERT_TRUE(server_.setMlkemSeed(server_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    const QByteArray mlkem_public_key = MlkemKeyPair::create().publicKey();
    ASSERT_FALSE(mlkem_public_key.isEmpty());

    bool key_added = false;
    from_server_ = [&](int index, QByteArray* message)
    {
        if (index != kAnonymousSessionChallenge)
            return;

        proto::key_exchange::SessionChallenge challenge;
        ASSERT_TRUE(parse(*message, &challenge));
        challenge.set_mlkem_public_key(mlkem_public_key.toStdString());
        *message = serialize(challenge);
        key_added = true;
    };

    ASSERT_TRUE(run([this]() { return client_result_ && server_result_; }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::SUCCESS);
    EXPECT_TRUE(key_added);
    EXPECT_TRUE(client_.peerMlkemPublicKey().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(AuthenticatorTest, InvalidMlkemKeyIsRefused)
{
    X25519KeyPair x25519_keys = X25519KeyPair::create();
    ASSERT_TRUE(x25519_keys.isValid());

    MlkemKeyPair mlkem_keys = MlkemKeyPair::create();
    ASSERT_TRUE(mlkem_keys.isValid());

    client_.setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_.setPeerPublicKey(x25519_keys.publicKey());

    ASSERT_TRUE(server_.setPrivateKey(x25519_keys.privateKey()));
    ASSERT_TRUE(server_.setMlkemSeed(mlkem_keys.seed()));
    ASSERT_TRUE(server_.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, kSessionType));

    from_server_ = [](int index, QByteArray* message)
    {
        if (index != kAnonymousSessionChallenge)
            return;

        proto::key_exchange::SessionChallenge challenge;
        ASSERT_TRUE(parse(*message, &challenge));
        challenge.set_mlkem_public_key(std::string(challenge.mlkem_public_key().size(), '\xFF'));
        *message = serialize(challenge);
    };

    ASSERT_TRUE(run([this]() { return client_result_.has_value(); }));
    EXPECT_EQ(*client_result_, Authenticator::ErrorCode::PROTOCOL_ERROR);
}

//--------------------------------------------------------------------------------------------------
// The fields a peer before 3.7.0 knows keep the bytes it puts on the wire for them.
TEST(KeyExchangeProto, LegacyFieldsKeepTheirWireFormat)
{
    proto::key_exchange::ClientHello client_hello;
    client_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    client_hello.set_identify(proto::key_exchange::IDENTIFY_ANONYMOUS_V0);
    client_hello.set_x25519_public_key("k");
    client_hello.set_iv("i");
    EXPECT_EQ(serialize(client_hello).toHex(), QByteArray("080210011a016b220169"));

    proto::key_exchange::ServerHello server_hello;
    server_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    server_hello.set_iv("i");
    server_hello.set_x25519_public_key("k");
    EXPECT_EQ(serialize(server_hello).toHex(), QByteArray("08021201691a016b"));

    proto::key_exchange::SrpIdentify identify;
    identify.set_username("u");
    EXPECT_EQ(serialize(identify).toHex(), QByteArray("0a0175"));

    proto::key_exchange::SrpServerKeyExchange server_key_exchange;
    server_key_exchange.set_number("n");
    server_key_exchange.set_generator("g");
    server_key_exchange.set_salt("s");
    server_key_exchange.set_b("b");
    server_key_exchange.set_iv("i");
    EXPECT_EQ(serialize(server_key_exchange).toHex(), QByteArray("0a016e1201671a01732201622a0169"));

    proto::key_exchange::SrpClientKeyExchange client_key_exchange;
    client_key_exchange.set_a("a");
    client_key_exchange.set_iv("i");
    EXPECT_EQ(serialize(client_key_exchange).toHex(), QByteArray("0a0161120169"));

    proto::key_exchange::SessionChallenge challenge;
    setOldVersion(challenge.mutable_version());
    challenge.set_session_types(1);
    challenge.set_cpu_cores(4);
    challenge.set_os_name("o");
    challenge.set_computer_name("c");
    challenge.set_arch("a");
    challenge.set_display_name("d");
    EXPECT_EQ(serialize(challenge).toHex(),
              QByteArray("0a060803100618011001180422016f2a01633201613a0164"));

    proto::key_exchange::SessionResponse response;
    setOldVersion(response.mutable_version());
    response.set_session_type(1);
    response.set_cpu_cores(4);
    response.set_os_name("o");
    response.set_computer_name("c");
    response.set_arch("a");
    response.set_display_name("d");
    response.set_probe(true);
    EXPECT_EQ(serialize(response).toHex(),
              QByteArray("0a060803100618011001180422016f2a01633201613a01644001"));
}
