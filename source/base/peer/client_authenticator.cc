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

#include "base/peer/client_authenticator.h"

#include <QSysInfo>

#include "base/location.h"
#include "base/logging.h"
#include "base/serialization.h"
#include "base/sys_info.h"
#include "base/version_constants.h"
#include "base/crypto/random.h"
#include "base/crypto/secure_byte_array.h"
#include "base/crypto/srp_math.h"
#include "base/crypto/x25519_key_pair.h"
#include "proto/key_exchange.h"

namespace {

const size_t kIvSize = 12; // 12 bytes.

//--------------------------------------------------------------------------------------------------
bool verifyNg(std::string_view N, std::string_view g)
{
    switch (N.size())
    {
        case 512: // 4096 bit
        {
            if (N != SrpMath::kNgPair_4096.first || g != SrpMath::kNgPair_4096.second)
                return false;
        }
        break;

        case 768: // 6144 bit
        {
            if (N != SrpMath::kNgPair_6144.first || g != SrpMath::kNgPair_6144.second)
                return false;
        }
        break;

        case 1024: // 8192 bit
        {
            if (N != SrpMath::kNgPair_8192.first || g != SrpMath::kNgPair_8192.second)
                return false;
        }
        break;

        // We do not allow groups less than 512 bytes (4096 bits).
        default:
            return false;
    }

    return true;
}

} // namespace

//--------------------------------------------------------------------------------------------------
ClientAuthenticator::ClientAuthenticator(QObject* parent)
    : Authenticator(parent)
{
    CLOG(TRACE) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
ClientAuthenticator::~ClientAuthenticator()
{
    CLOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::setPeerPublicKey(const QByteArray& public_key)
{
    CLOG(TRACE) << "Public key assigned:" << public_key.size();
    peer_public_key_ = public_key;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::setIdentify(proto::key_exchange::Identify identify)
{
    CLOG(TRACE) << "Identify assigned:" << identify;
    identify_ = identify;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::setUserName(const QString& username)
{
    CLOG(TRACE) << "User name assigned";
    username_ = username;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::setPassword(const SecureString& password)
{
    CLOG(TRACE) << "Password assigned";
    password_ = password;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::setSessionType(quint32 session_type)
{
    CLOG(TRACE) << "Session type assigned:" << session_type;
    session_type_ = session_type;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::setDisplayName(const QString& display_name)
{
    CLOG(TRACE) << "Display name assigned:" << display_name;
    display_name_ = display_name;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::setProbe(bool probe)
{
    CLOG(TRACE) << "Probe flag assigned:" << probe;
    is_probe_ = probe;
}

//--------------------------------------------------------------------------------------------------
bool ClientAuthenticator::onStarted()
{
    sendClientHello();
    return true;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::onReceived(const QByteArray& buffer)
{
    switch (internal_state_)
    {
        case InternalState::READ_SERVER_HELLO:
        {
            if (readServerHello(buffer))
            {
                switch (identify_)
                {
                    case proto::key_exchange::IDENTIFY_ANONYMOUS_V0:
                    case proto::key_exchange::IDENTIFY_ANONYMOUS_V1:
                        internal_state_ = InternalState::READ_SESSION_CHALLENGE;
                        break;

                    case proto::key_exchange::IDENTIFY_SRP:
                        sendIdentify();
                        break;

                    default:
                        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
                        break;
                }
            }
        }
        break;

        case InternalState::READ_SERVER_KEY_EXCHANGE:
        {
            if (readServerKeyExchange(buffer))
                sendClientKeyExchange();
        }
        break;

        case InternalState::READ_SESSION_CHALLENGE:
        {
            if (readSessionChallenge(buffer))
                sendSessionResponse();
        }
        break;

        default:
            finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
            return;
    }
}

//--------------------------------------------------------------------------------------------------
QByteArray ClientAuthenticator::keyLabel(Direction direction) const
{
    return direction == Direction::ENCRYPT ?
        QByteArrayLiteral("aspia/v1/c2s") : QByteArrayLiteral("aspia/v1/s2c");
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::sendClientHello()
{
    switch (identify_)
    {
        case proto::key_exchange::IDENTIFY_ANONYMOUS_V0:
        case proto::key_exchange::IDENTIFY_ANONYMOUS_V1:
        case proto::key_exchange::IDENTIFY_SRP:
            break;

        default:
            finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
            return;
    }

    // We do not allow anonymous connections without a peer public key.
    if (identify_ != proto::key_exchange::IDENTIFY_SRP && peer_public_key_.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    proto::key_exchange::ClientHello client_hello;
    client_hello.set_encryption(proto::key_exchange::ENCRYPTION_AES256_GCM);
    client_hello.set_identify(identify_);

    // Both paths use ephemeral X25519.
    // ANONYMOUS_V0: derive shared with the server's known long-term public key (peer_public_key_) right now.
    // ANONYMOUS_V1, SRP: only generate the keypair, the shared is computed later in readServerHello
    // when the server's ephemeral public key arrives.
    encrypt_iv_ = Random::byteArray(kIvSize);
    if (encrypt_iv_.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    x25519_key_pair_ = X25519KeyPair::create();
    if (!x25519_key_pair_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    QByteArray x25519_public_key = x25519_key_pair_.publicKey();
    if (x25519_public_key.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    client_hello.set_x25519_public_key(x25519_public_key.toStdString());

    mlkem_key_pair_ = MlkemKeyPair::create();
    if (!mlkem_key_pair_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    QByteArray mlkem_public_key = mlkem_key_pair_.publicKey();
    if (mlkem_public_key.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    client_hello.set_iv(encrypt_iv_.toStdString());
    client_hello.set_handshake_version(kCurrentHandshakeVersion);
    client_hello.set_mlkem_public_key(mlkem_public_key.toStdString());

    if (identify_ == proto::key_exchange::IDENTIFY_ANONYMOUS_V0)
    {
        SecureByteArray x25519_secret(x25519_key_pair_.sessionKey(peer_public_key_));
        if (x25519_secret.isEmpty())
        {
            finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
            return;
        }

        // ANONYMOUS_V0 order: secret before ClientHello bytes (server can compute the secret
        // immediately after parsing the peer's x25519_public_key from CH, so it mirrors this).
        appendTranscript(x25519_secret.toByteArray());

        // No further use of the keypair.
        x25519_key_pair_ = X25519KeyPair();
    }
    else if (!peer_public_key_.isEmpty())
    {
        QByteArray mlkem_ciphertext;
        SecureByteArray mlkem_static_secret(
            MlkemKeyPair::encapsulate(peer_public_key_, &mlkem_ciphertext));
        if (mlkem_static_secret.isEmpty())
        {
            CLOG(ERROR) << "Unable to encapsulate to the long-term ML-KEM key of the server";
            finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
            return;
        }

        // Order: secret before ClientHello bytes, the same way as ANONYMOUS_V0.
        appendTranscript(mlkem_static_secret.toByteArray());

        client_hello.set_mlkem_ciphertext(mlkem_ciphertext.toStdString());
    }

    QByteArray message = serialize(client_hello);
    if (message.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    appendTranscript(message);

    CLOG(TRACE) << "Sending: ClientHello (" << message.size() << ")";
    emit sig_outgoingMessage(message, false);
    internal_state_ = InternalState::READ_SERVER_HELLO;
}

//--------------------------------------------------------------------------------------------------
bool ClientAuthenticator::readServerHello(const QByteArray& buffer)
{
    CLOG(TRACE) << "Received: ServerHello (" << buffer.size() << ")";

    if (buffer.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    proto::key_exchange::ServerHello server_hello;
    if (!parse(buffer, &server_hello))
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    CLOG(TRACE) << "Encryption:" << server_hello.encryption();

    encryption_ = server_hello.encryption();
    switch (encryption_)
    {
        case proto::key_exchange::ENCRYPTION_AES256_GCM:
            break;

        default:
            finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
            return false;
    }

    handshake_version_ = server_hello.handshake_version();
    if (handshake_version_ < minimum_handshake_version_ || handshake_version_ > kCurrentHandshakeVersion)
    {
        CLOG(ERROR) << "Unsupported handshake version:" << handshake_version_ << "(minimum:"
                    << minimum_handshake_version_ << ")";
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    if (identify_ == proto::key_exchange::IDENTIFY_ANONYMOUS_V1 &&
        handshake_version_ < proto::key_exchange::HANDSHAKE_VERSION_1)
    {
        CLOG(ERROR) << "Handshake version" << handshake_version_ << "does not support ANONYMOUS_V1";
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    if (identify_ == proto::key_exchange::IDENTIFY_SRP && !peer_public_key_.isEmpty() &&
        server_hello.mlkem_public_key_hash() != mlkemPublicKeyHash(peer_public_key_, encrypt_iv_).toStdString())
    {
        CLOG(ERROR) << "The long-term ML-KEM key of the server has changed";
        finish(FROM_HERE, ErrorCode::KEY_CHANGED);
        return false;
    }

    // All modes require ServerHello.iv (server's ephemeral or final IV for the upcoming
    // encryption). SRP and ANONYMOUS_V1 additionally require server's ephemeral x25519_public_key.
    // ANONYMOUS_V0 never carries server x25519_public_key in SH (server's long-term key is
    // pre-shared).
    decrypt_iv_ = QByteArray::fromStdString(server_hello.iv());
    if (decrypt_iv_.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    // For ANONYMOUS_V0, the server does not send the public key, because we already know the
    // server's public key.
    const QByteArray server_public_key = QByteArray::fromStdString(server_hello.x25519_public_key());

    const bool has_ephemeral_key = (identify_ != proto::key_exchange::IDENTIFY_ANONYMOUS_V0);

    // Public key is required for SRP and ANONYMOUS_V1.
    if (has_ephemeral_key == server_public_key.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    if (has_ephemeral_key)
    {
        if (!x25519_key_pair_.isValid())
        {
            finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
            return false;
        }

        // SRP, ANONYMOUS_V1: derive the shared secret with the server's ephemeral pubkey just
        // received.
        // Order on the wire: ClientHello || x25519_secret || mlkem_secret || ServerHello.
        SecureByteArray x25519_secret(x25519_key_pair_.sessionKey(server_public_key));
        if (x25519_secret.isEmpty())
        {
            finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
            return false;
        }

        appendTranscript(x25519_secret.toByteArray());

        // No further use of the keypair.
        x25519_key_pair_ = X25519KeyPair();
    }

    if (handshake_version_ == proto::key_exchange::HANDSHAKE_VERSION_1)
    {
        SecureByteArray mlkem_secret(
            mlkem_key_pair_.decapsulate(QByteArray::fromStdString(server_hello.mlkem_ciphertext())));
        if (mlkem_secret.isEmpty())
        {
            finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
            return false;
        }

        appendTranscript(mlkem_secret.toByteArray());
    }

    mlkem_key_pair_ = MlkemKeyPair();

    appendTranscript(buffer);

    // ANONYMOUS_V0: hash covers x25519_secret || ClientHello || mlkem_secret || ServerHello.
    // ANONYMOUS_V1: mlkem_static_secret || ClientHello || x25519_secret || mlkem_secret ||
    // ServerHello.
    // SRP: [mlkem_static_secret ||] ClientHello || x25519_secret || mlkem_secret || ServerHello.
    // The session_key derived from it protects all subsequent handshake messages (SrpIdentify,
    // SrpServerKeyExchange, SrpClientKeyExchange for SRP;
    // SessionChallenge / SessionResponse for all modes).
    CLOG(TRACE) << "Session key is ready";
    setSessionKeyReady();

    return true;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::sendIdentify()
{
    if (username_.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    proto::key_exchange::SrpIdentify identify;
    identify.set_username(username_.toStdString());

    QByteArray message = serialize(identify);
    if (message.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    CLOG(TRACE) << "Sending: Identify (" << message.size() << ")";
    appendTranscript(message);

    emit sig_outgoingMessage(message, true);
    internal_state_ = InternalState::READ_SERVER_KEY_EXCHANGE;
}

//--------------------------------------------------------------------------------------------------
bool ClientAuthenticator::readServerKeyExchange(const QByteArray& buffer)
{
    CLOG(TRACE) << "Received: ServerKeyExchange (" << buffer.size() << ")";

    if (buffer.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    appendTranscript(buffer);

    proto::key_exchange::SrpServerKeyExchange server_key_exchange;
    if (!parse(buffer, &server_key_exchange))
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    if (server_key_exchange.salt().empty() || server_key_exchange.b().empty())
    {
        CLOG(ERROR) << "Salt size:" << server_key_exchange.salt().size();
        CLOG(ERROR) << "B size:" << server_key_exchange.b().size();

        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    if (!verifyNg(server_key_exchange.number(), server_key_exchange.generator()))
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    N_ = BigNum::fromStdString(server_key_exchange.number());
    if (!N_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    g_ = BigNum::fromStdString(server_key_exchange.generator());
    if (!g_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    s_ = BigNum::fromStdString(server_key_exchange.salt());
    if (!s_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    B_ = BigNum::fromStdString(server_key_exchange.b());
    if (!B_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    decrypt_iv_ = QByteArray::fromStdString(server_key_exchange.iv());
    if (decrypt_iv_.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    a_ = BigNum::fromByteArray(Random::byteArray(128)); // 1024 bits.
    if (!a_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    A_ = SrpMath::calc_A(a_, N_, g_);
    if (!A_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    encrypt_iv_ = Random::byteArray(kIvSize);
    if (encrypt_iv_.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    if (!SrpMath::verify_B_mod_N(B_, N_))
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    // SRP key computation is deferred to sendClientKeyExchange so that on both sides the
    // transcript hash absorbs ClientKeyExchange before the SRP key is mixed in.
    return true;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::sendClientKeyExchange()
{
    if (encrypt_iv_.isEmpty() || !A_.isValid() || !B_.isValid() || !N_.isValid() || !g_.isValid() || !a_.isValid())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    BigNum u = SrpMath::calc_u(A_, B_, N_);
    if (!u.isValid())
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return;
    }

    BigNum x = SrpMath::calc_x(s_, username_, password_);
    if (!x.isValid())
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return;
    }

    BigNum key = SrpMath::calcClientKey(N_, B_, g_, x, a_, u);
    if (!key.isValid())
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return;
    }

    SecureByteArray srp_raw_key(key.toByteArray());
    if (srp_raw_key.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    proto::key_exchange::SrpClientKeyExchange client_key_exchange;
    client_key_exchange.set_a(A_.toStdString());
    client_key_exchange.set_iv(encrypt_iv_.toStdString());

    if (handshake_version_ >= proto::key_exchange::HANDSHAKE_VERSION_1)
        client_key_exchange.set_proof(srpProof(client_key_exchange.a(), srp_raw_key).toStdString());

    QByteArray message = serialize(client_key_exchange);
    if (message.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    CLOG(TRACE) << "Sending: ClientKeyExchange (" << message.size() << ")";
    appendTranscript(message);

    // Still encrypted under the ephemeral key (channel rebuilds the encryptor on the next
    // sig_keyChanged after this message is queued and encrypted).
    emit sig_outgoingMessage(message, true);
    internal_state_ = InternalState::READ_SESSION_CHALLENGE;

    // Mix the SRP key after SrpClientKeyExchange. Transcript now covers full handshake +
    // srp_raw_key. The new sessionKey() switches the channel to the final key, used for
    // SessionChallenge / SessionResponse.
    appendTranscript(srp_raw_key.toByteArray());

    CLOG(TRACE) << "Session key is ready";
    setSessionKeyReady();
}

//--------------------------------------------------------------------------------------------------
bool ClientAuthenticator::readSessionChallenge(const QByteArray& buffer)
{
    CLOG(TRACE) << "Received: SessionChallenge (" << buffer.size() << ")";

    if (buffer.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return false;
    }

    proto::key_exchange::SessionChallenge challenge;
    if (!parse(buffer, &challenge))
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    if (!(challenge.session_types() & session_type_))
    {
        finish(FROM_HERE, ErrorCode::SESSION_DENIED);
        return false;
    }

    if (!setPeerOsName(challenge.os_name()) ||
        !setPeerComputerName(challenge.computer_name()) ||
        !setPeerArch(challenge.arch()) ||
        !setPeerDisplayName(challenge.display_name()) ||
        !setPeerVersion(challenge.version()))
    {
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    CLOG(TRACE) << "Server (version:" << peerVersion().toString() << "name:" << peerComputerName()
                << "os:" << peerOsName() << "cores:" << challenge.cpu_cores()
                << "arch:" << peerArch() << "display_name:" << peerDisplayName() << ")";

    if (peerVersion() < kMinimumSupportedVersion)
    {
        finish(FROM_HERE, ErrorCode::VERSION_ERROR);
        return false;
    }

    if (handshake_version_ == proto::key_exchange::HANDSHAKE_VERSION_0 && peerVersion() >= kVersion_3_7_0)
    {
        CLOG(ERROR) << "Legacy handshake from peer version" << peerVersion();
        finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
        return false;
    }

    if (identify_ != proto::key_exchange::IDENTIFY_ANONYMOUS_V1 && !challenge.mlkem_public_key().empty())
    {
        QByteArray ciphertext;

        if (MlkemKeyPair::encapsulate(QByteArray::fromStdString(challenge.mlkem_public_key()), &ciphertext).isEmpty())
        {
            CLOG(ERROR) << "Invalid ML-KEM public key of the server";
            finish(FROM_HERE, ErrorCode::PROTOCOL_ERROR);
            return false;
        }

        peer_mlkem_public_key_ = challenge.mlkem_public_key();
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void ClientAuthenticator::sendSessionResponse()
{
    proto::key_exchange::SessionResponse response;
    response.set_session_type(session_type_);

    proto::peer::Version* version = response.mutable_version();
    version->set_major(ASPIA_VERSION_MAJOR);
    version->set_minor(ASPIA_VERSION_MINOR);
    version->set_patch(ASPIA_VERSION_PATCH);
    version->set_revision(GIT_COMMIT_COUNT);

    response.set_os_name(SysInfo::operatingSystemName().toStdString());
    response.set_computer_name(SysInfo::computerName().left(kMaxComputerNameLength).toStdString());
    response.set_cpu_cores(static_cast<quint32>(SysInfo::processorThreads()));
    response.set_display_name(display_name_.toStdString());
    response.set_arch(QSysInfo::buildCpuArchitecture().toStdString());
    response.set_probe(is_probe_);

    QByteArray message = serialize(response);
    if (message.isEmpty())
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
        return;
    }

    CLOG(TRACE) << "Sending: SessionResponse (" << message.size() << ")";
    emit sig_outgoingMessage(message, true);
    finish(FROM_HERE, ErrorCode::SUCCESS);
}
