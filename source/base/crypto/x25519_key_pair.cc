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

#include "base/crypto/x25519_key_pair.h"

#include "base/logging.h"
#include "base/crypto/secure_byte_array.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>

//--------------------------------------------------------------------------------------------------
X25519KeyPair::X25519KeyPair() = default;

//--------------------------------------------------------------------------------------------------
X25519KeyPair::X25519KeyPair(EVP_PKEY_ptr&& pkey) noexcept
    : pkey_(std::move(pkey))
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
X25519KeyPair::X25519KeyPair(X25519KeyPair&& other) noexcept
    : pkey_(std::move(other.pkey_))
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
X25519KeyPair& X25519KeyPair::operator=(X25519KeyPair&& other) noexcept
{
    if (&other != this)
        pkey_ = std::move(other.pkey_);

    return *this;
}

//--------------------------------------------------------------------------------------------------
X25519KeyPair::~X25519KeyPair() = default;

//--------------------------------------------------------------------------------------------------
// static
X25519KeyPair X25519KeyPair::create()
{
    EVP_PKEY_CTX_ptr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr));
    if (!ctx)
    {
        LOG(ERROR) << "EVP_PKEY_CTX_new_id failed";
        return X25519KeyPair();
    }

    if (EVP_PKEY_keygen_init(ctx.get()) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_keygen_init failed";
        return X25519KeyPair();
    }

    EVP_PKEY* private_key = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &private_key) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_keygen failed";
        return X25519KeyPair();
    }

    return X25519KeyPair(EVP_PKEY_ptr(private_key));
}

//--------------------------------------------------------------------------------------------------
// static
X25519KeyPair X25519KeyPair::fromPrivateKey(const SecureByteArray& private_key)
{
    if (private_key.isEmpty())
    {
        LOG(ERROR) << "Empty private key";
        return X25519KeyPair();
    }

    return X25519KeyPair(EVP_PKEY_ptr(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr,
        reinterpret_cast<const quint8*>(private_key.constData()), private_key.size())));
}

//--------------------------------------------------------------------------------------------------
bool X25519KeyPair::isValid() const
{
    return pkey_ != nullptr;
}

//--------------------------------------------------------------------------------------------------
SecureByteArray X25519KeyPair::privateKey() const
{
    size_t private_key_length = 0;

    if (EVP_PKEY_get_raw_private_key(pkey_.get(), nullptr, &private_key_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_get_raw_private_key failed";
        return SecureByteArray();
    }

    if (!private_key_length)
    {
        LOG(ERROR) << "Invalid private key size";
        return SecureByteArray();
    }

    QByteArray private_key;
    private_key.resize(static_cast<qsizetype>(private_key_length));

    if (EVP_PKEY_get_raw_private_key(pkey_.get(), reinterpret_cast<quint8*>(private_key.data()),
        &private_key_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_get_raw_private_key failed";
        return SecureByteArray();
    }

    if (private_key.size() != private_key_length)
    {
        LOG(ERROR) << "Invalid private key size";
        return SecureByteArray();
    }

    return SecureByteArray(std::move(private_key));
}

//--------------------------------------------------------------------------------------------------
QByteArray X25519KeyPair::publicKey() const
{
    size_t public_key_length = 0;

    if (EVP_PKEY_get_raw_public_key(pkey_.get(), nullptr, &public_key_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_get_raw_public_key failed";
        return QByteArray();
    }

    if (!public_key_length)
    {
        LOG(ERROR) << "Invalid public key size";
        return QByteArray();
    }

    QByteArray public_key;
    public_key.resize(static_cast<qsizetype>(public_key_length));

    if (EVP_PKEY_get_raw_public_key(pkey_.get(), reinterpret_cast<quint8*>(public_key.data()),
        &public_key_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_get_raw_public_key failed";
        return QByteArray();
    }

    if (public_key.size() != public_key_length)
    {
        LOG(ERROR) << "Invalid public key size";
        return QByteArray();
    }

    return public_key;
}

//--------------------------------------------------------------------------------------------------
SecureByteArray X25519KeyPair::sessionKey(const QByteArray& peer_public_key) const
{
    if (peer_public_key.isEmpty())
    {
        LOG(ERROR) << "Empty peer public key";
        return SecureByteArray();
    }

    EVP_PKEY_ptr public_key(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr,
        reinterpret_cast<const quint8*>(peer_public_key.data()), peer_public_key.size()));
    if (!public_key)
    {
        LOG(ERROR) << "EVP_PKEY_new_raw_public_key failed";
        return SecureByteArray();
    }

    EVP_PKEY_CTX_ptr ctx(EVP_PKEY_CTX_new(pkey_.get(), nullptr));
    if (!ctx)
    {
        LOG(ERROR) << "EVP_PKEY_CTX_new failed";
        return SecureByteArray();
    }

    if (EVP_PKEY_derive_init(ctx.get()) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_derive_init failed";
        return SecureByteArray();
    }

    if (EVP_PKEY_derive_set_peer(ctx.get(), public_key.get()) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_derive_set_pee failed";
        return SecureByteArray();
    }

    size_t session_key_length = 0;

    if (EVP_PKEY_derive(ctx.get(), nullptr, &session_key_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_derive failed";
        return SecureByteArray();
    }

    if (!session_key_length)
    {
        LOG(ERROR) << "Invalid session key size";
        return SecureByteArray();
    }

    QByteArray session_key;
    session_key.resize(static_cast<qsizetype>(session_key_length));

    if (EVP_PKEY_derive(ctx.get(), reinterpret_cast<quint8*>(session_key.data()),
        &session_key_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_derive failed";
        return SecureByteArray();
    }

    if (session_key.size() != session_key_length)
    {
        LOG(ERROR) << "Invalid session key size";
        return SecureByteArray();
    }

    // RFC 7748 section 6.1: the X25519 function produces the all-zero value when operating on
    // a low-order peer public key, which would force the shared secret to a value the peer can
    // pick. Modern OpenSSL rejects these inputs internally, but we duplicate the check here as
    // defense in depth against older or alternative crypto backends. Constant-time compare.
    static const quint8 kAllZero[32] = {};
    DCHECK_EQ(session_key.size(), static_cast<qsizetype>(sizeof(kAllZero)));
    if (CRYPTO_memcmp(session_key.data(), kAllZero, sizeof(kAllZero)) == 0)
    {
        LOG(ERROR) << "All-zero shared secret (low-order peer public key)";
        return SecureByteArray();
    }

    return SecureByteArray(std::move(session_key));
}
