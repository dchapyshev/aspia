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

#ifndef BASE_PEER_SERVER_AUTHENTICATOR_H
#define BASE_PEER_SERVER_AUTHENTICATOR_H

#include "base/shared_pointer.h"
#include "base/crypto/big_num.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/x25519_key_pair.h"
#include "base/peer/authenticator.h"
#include "base/peer/user_list.h"

class ServerAuthenticator final : public Authenticator
{
    Q_OBJECT

public:
    explicit ServerAuthenticator(QObject* parent = nullptr);
    ~ServerAuthenticator() final;

    enum class AnonymousAccess
    {
        ENABLE, // Anonymous access is enabled.
        DISABLE // Anonymous access is disabled.
    };

    void setUserList(SharedPointer<UserList> user_list);
    [[nodiscard]] bool setPrivateKey(const SecureByteArray& private_key);
    [[nodiscard]] bool setMlkemSeed(const SecureByteArray& seed);

    // Enables or disables anonymous access.
    // |session_types] allowed session types for anonymous access.
    // The private key or the ML-KEM seed must be set up for anonymous access.
    // By default, anonymous access is disabled.
    [[nodiscard]] bool setAnonymousAccess(AnonymousAccess anonymous_access, quint32 session_types);

protected:
    // Authenticator implementation.
    [[nodiscard]] bool onStarted() final;
    void onReceived(const QByteArray& buffer) final;
    [[nodiscard]] QByteArray keyLabel(Direction direction) const final;

private:
    void onClientHello(const QByteArray& buffer);
    void onIdentify(const QByteArray& buffer);
    void onClientKeyExchange(const QByteArray& buffer);
    void doSessionChallenge();
    void onSessionResponse(const QByteArray& buffer);
    [[nodiscard]] QByteArray createSrpKey();

    SharedPointer<UserList> user_list_;

    enum class InternalState
    {
        READ_CLIENT_HELLO,
        READ_IDENTIFY,
        READ_CLIENT_KEY_EXCHANGE,
        READ_SESSION_RESPONSE
    };

    AnonymousAccess anonymous_access_ = AnonymousAccess::DISABLE;
    InternalState internal_state_ = InternalState::READ_CLIENT_HELLO;

    // Bitmask of allowed session types.
    quint32 session_types_ = 0;

    X25519KeyPair x25519_key_pair_;
    MlkemKeyPair mlkem_key_pair_;

    BigNum N_;
    BigNum g_;
    BigNum v_;
    BigNum s_;
    BigNum b_;
    BigNum B_;
    BigNum A_;

    Q_DISABLE_COPY_MOVE(ServerAuthenticator)
};

#endif // BASE_PEER_SERVER_AUTHENTICATOR_H
