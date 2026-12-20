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

#ifndef BASE_PEER_AUTHENTICATOR_H
#define BASE_PEER_AUTHENTICATOR_H

#include <QObject>
#include <QVersionNumber>

#include "base/logging.h"
#include "base/crypto/generic_hash.h"

class Location;
class QTimer;
class SecureByteArray;

namespace proto::key_exchange {
enum Encryption : int;
enum HandshakeVersion : int;
enum Identify : int;
} // namespace proto::key_exchange

namespace proto::peer {
class Version;
} // namespace proto::peer

class Authenticator : public QObject
{
    Q_OBJECT

public:
    explicit Authenticator(QObject* parent);
    virtual ~Authenticator() override;

    enum class State
    {
        STOPPED, // The authenticator has not been started yet.
        PENDING, // The authenticator is waiting for completion.
        FAILED,  // The authenticator failed.
        SUCCESS  // The authenticator completed successfully.
    };
    Q_ENUM(State)

    enum class ErrorCode
    {
        SUCCESS,
        UNKNOWN_ERROR,
        PROTOCOL_ERROR,
        VERSION_ERROR,
        ACCESS_DENIED,
        SESSION_DENIED,
        KEY_CHANGED
    };
    Q_ENUM(ErrorCode)

    enum class Direction
    {
        ENCRYPT,
        DECRYPT
    };
    Q_ENUM(Direction)

    static const proto::key_exchange::HandshakeVersion kCurrentHandshakeVersion;
    static const size_t kMaxComputerNameLength = 64;

    void setMinimumHandshakeVersion(proto::key_exchange::HandshakeVersion version);
    void start();

    [[nodiscard]] proto::key_exchange::Identify identify() const { return identify_; }
    [[nodiscard]] proto::key_exchange::Encryption encryption() const { return encryption_; }
    [[nodiscard]] const QVersionNumber& peerVersion() const { return peer_version_; }
    [[nodiscard]] const std::string& peerOsName() const { return peer_os_name_; }
    [[nodiscard]] const std::string& peerComputerName() const { return peer_computer_name_; }
    [[nodiscard]] const std::string& peerArch() const { return peer_arch_; }
    [[nodiscard]] const std::string& peerDisplayName() const { return peer_display_name_; }
    [[nodiscard]] const std::string& peerMlkemPublicKey() const { return peer_mlkem_public_key_; }
    [[nodiscard]] quint32 sessionType() const { return session_type_; }
    [[nodiscard]] const std::string& userName() const { return user_name_; }
    [[nodiscard]] qint64 userId() const { return user_id_; }
    [[nodiscard]] bool isProbe() const { return is_probe_; }

    // Returns the current state.
    [[nodiscard]] State state() const { return state_; }

    // Key for the requested direction. Channels read it after sig_keyChanged(). Returns an empty
    // array until setSessionKeyReady() has been called, so accidental reads before the handshake
    // has finalized the master fail early instead of silently producing a partial-state digest.
    // The key is SHA-256(master || keyLabel()), which gives cryptographically independent c2s and
    // s2c keys.
    [[nodiscard]] SecureByteArray sessionKey(Direction direction) const;
    [[nodiscard]] const QByteArray& iv(Direction direction) const;

public slots:
    void onIncomingMessage(const QByteArray& data);

signals:
    void sig_outgoingMessage(const QByteArray& data, bool encrypted);
    void sig_keyChanged();
    void sig_finished(Authenticator::ErrorCode error_code);

protected:
    LOG_DECLARE_CONTEXT(Authenticator);

    [[nodiscard]] virtual bool onStarted() = 0;
    virtual void onReceived(const QByteArray& buffer) = 0;

    // Returns a per-direction label that gets mixed with the master to produce direction-specific
    // keys.
    [[nodiscard]] virtual QByteArray keyLabel(Direction direction) const = 0;

    // Feeds key material (handshake bytes and/or raw shared secrets) into the running transcript
    // accumulator that produces the session key. Order must match on both peers. Subclasses feed
    // the handshake messages and the secrets, so the key is bound to the full transcript.
    void appendTranscript(const QByteArray& data);

    // Marks the transcript as finalized: subsequent sessionKey() calls return real keys, and the
    // sig_keyChanged signal is emitted so channels can install their encryptor/decryptor.
    void setSessionKeyReady();

    // What the client shows the server to prove that it derived |srp_key|. Both ends compute it
    // before SrpClientKeyExchange, which carries it, gets into the transcript.
    [[nodiscard]] QByteArray srpProof(std::string_view A, const SecureByteArray& srp_key) const;

    [[nodiscard]] static QByteArray mlkemPublicKeyHash(
        const QByteArray& public_key, const QByteArray& client_hello_iv);

    void finish(const Location& location, ErrorCode error_code);

    [[nodiscard]] bool setPeerVersion(const proto::peer::Version& version);
    [[nodiscard]] bool setPeerOsName(std::string_view name);
    [[nodiscard]] bool setPeerComputerName(std::string_view name);
    [[nodiscard]] bool setPeerArch(std::string_view arch);
    [[nodiscard]] bool setPeerDisplayName(std::string_view display_name);

    proto::key_exchange::HandshakeVersion minimum_handshake_version_;

    proto::key_exchange::Encryption encryption_;
    proto::key_exchange::Identify identify_;
    proto::key_exchange::HandshakeVersion handshake_version_;
    QByteArray encrypt_iv_;
    QByteArray decrypt_iv_;
    std::string peer_mlkem_public_key_;

    quint32 session_type_ = 0; // Selected session type.
    std::string user_name_;
    qint64 user_id_ = 0; // Database id of the authenticated user (server-side only).
    bool is_probe_ = false;

private:
    GenericHash transcript_hash_;
    bool key_ready_ = false;
    QTimer* timer_ = nullptr;
    State state_ = State::STOPPED;
    QVersionNumber peer_version_; // Remote peer version.
    std::string peer_os_name_;
    std::string peer_computer_name_;
    std::string peer_arch_;
    std::string peer_display_name_;
};

Q_DECLARE_METATYPE(Authenticator::ErrorCode)

#endif // BASE_PEER_AUTHENTICATOR_H
