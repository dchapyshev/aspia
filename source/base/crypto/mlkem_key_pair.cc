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

#include "base/crypto/mlkem_key_pair.h"

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/params.h>

#include "base/logging.h"
#include "base/crypto/secure_byte_array.h"

namespace {

const char kAlgorithm[] = "ML-KEM-1024";

// The seed is d || z from FIPS 203, the key pair is derived from it.
const qsizetype kSeedSize = 64;

} // namespace

//--------------------------------------------------------------------------------------------------
MlkemKeyPair::MlkemKeyPair() = default;

//--------------------------------------------------------------------------------------------------
MlkemKeyPair::MlkemKeyPair(EVP_PKEY_ptr&& pkey) noexcept
    : pkey_(std::move(pkey))
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
MlkemKeyPair::MlkemKeyPair(MlkemKeyPair&& other) noexcept
    : pkey_(std::move(other.pkey_))
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
MlkemKeyPair& MlkemKeyPair::operator=(MlkemKeyPair&& other) noexcept
{
    if (&other != this)
        pkey_ = std::move(other.pkey_);

    return *this;
}

//--------------------------------------------------------------------------------------------------
MlkemKeyPair::~MlkemKeyPair() = default;

//--------------------------------------------------------------------------------------------------
// static
MlkemKeyPair MlkemKeyPair::create()
{
    EVP_PKEY_CTX_ptr ctx(EVP_PKEY_CTX_new_from_name(nullptr, kAlgorithm, nullptr));
    if (!ctx)
    {
        LOG(ERROR) << "EVP_PKEY_CTX_new_from_name failed";
        return MlkemKeyPair();
    }

    if (EVP_PKEY_keygen_init(ctx.get()) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_keygen_init failed";
        return MlkemKeyPair();
    }

    EVP_PKEY* pkey = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &pkey) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_keygen failed";
        return MlkemKeyPair();
    }

    return MlkemKeyPair(EVP_PKEY_ptr(pkey));
}

//--------------------------------------------------------------------------------------------------
// static
MlkemKeyPair MlkemKeyPair::fromSeed(const SecureByteArray& seed)
{
    if (seed.size() != kSeedSize)
    {
        LOG(ERROR) << "Invalid seed size:" << seed.size();
        return MlkemKeyPair();
    }

    EVP_PKEY_CTX_ptr ctx(EVP_PKEY_CTX_new_from_name(nullptr, kAlgorithm, nullptr));
    if (!ctx)
    {
        LOG(ERROR) << "EVP_PKEY_CTX_new_from_name failed";
        return MlkemKeyPair();
    }

    if (EVP_PKEY_fromdata_init(ctx.get()) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_fromdata_init failed";
        return MlkemKeyPair();
    }

    OSSL_PARAM params[] =
    {
        OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_ML_KEM_SEED,
            const_cast<char*>(seed.constData()), static_cast<size_t>(seed.size())),
        OSSL_PARAM_construct_end()
    };

    EVP_PKEY* pkey = nullptr;
    if (EVP_PKEY_fromdata(ctx.get(), &pkey, EVP_PKEY_KEYPAIR, params) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_fromdata failed";
        return MlkemKeyPair();
    }

    return MlkemKeyPair(EVP_PKEY_ptr(pkey));
}

//--------------------------------------------------------------------------------------------------
// static
SecureByteArray MlkemKeyPair::encapsulate(const QByteArray& public_key, QByteArray* ciphertext)
{
    CHECK(ciphertext);
    ciphertext->clear();

    if (public_key.isEmpty())
    {
        LOG(ERROR) << "Empty public key";
        return SecureByteArray();
    }

    EVP_PKEY_ptr pkey(EVP_PKEY_new_raw_public_key_ex(nullptr, kAlgorithm, nullptr,
        reinterpret_cast<const quint8*>(public_key.constData()), static_cast<size_t>(public_key.size())));
    if (!pkey)
    {
        LOG(ERROR) << "EVP_PKEY_new_raw_public_key_ex failed (size:" << public_key.size() << ")";
        return SecureByteArray();
    }

    EVP_PKEY_CTX_ptr ctx(EVP_PKEY_CTX_new_from_pkey(nullptr, pkey.get(), nullptr));
    if (!ctx)
    {
        LOG(ERROR) << "EVP_PKEY_CTX_new_from_pkey failed";
        return SecureByteArray();
    }

    if (EVP_PKEY_encapsulate_init(ctx.get(), nullptr) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_encapsulate_init failed";
        return SecureByteArray();
    }

    size_t ciphertext_length = 0;
    size_t secret_length = 0;

    if (EVP_PKEY_encapsulate(ctx.get(), nullptr, &ciphertext_length, nullptr, &secret_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_encapsulate failed";
        return SecureByteArray();
    }

    if (!ciphertext_length || !secret_length)
    {
        LOG(ERROR) << "Invalid encapsulation sizes (ciphertext:" << ciphertext_length << "secret:"
                   << secret_length << ")";
        return SecureByteArray();
    }

    QByteArray buffer;
    buffer.resize(static_cast<qsizetype>(ciphertext_length));

    QByteArray secret;
    secret.resize(static_cast<qsizetype>(secret_length));

    const int result = EVP_PKEY_encapsulate(ctx.get(), reinterpret_cast<quint8*>(buffer.data()),
        &ciphertext_length, reinterpret_cast<quint8*>(secret.data()), &secret_length);
    SecureByteArray shared_secret(std::move(secret));

    if (result != 1)
    {
        LOG(ERROR) << "EVP_PKEY_encapsulate failed";
        return SecureByteArray();
    }

    if (buffer.size() != static_cast<qsizetype>(ciphertext_length) ||
        shared_secret.size() != static_cast<qsizetype>(secret_length))
    {
        LOG(ERROR) << "Invalid encapsulation sizes (ciphertext:" << ciphertext_length << "secret:"
                   << secret_length << ")";
        return SecureByteArray();
    }

    *ciphertext = std::move(buffer);
    return shared_secret;
}

//--------------------------------------------------------------------------------------------------
bool MlkemKeyPair::isValid() const
{
    return pkey_ != nullptr;
}

//--------------------------------------------------------------------------------------------------
SecureByteArray MlkemKeyPair::seed() const
{
    if (!pkey_)
    {
        LOG(ERROR) << "Invalid key pair";
        return SecureByteArray();
    }

    QByteArray buffer;
    buffer.resize(kSeedSize);

    size_t seed_length = 0;

    const int result = EVP_PKEY_get_octet_string_param(pkey_.get(), OSSL_PKEY_PARAM_ML_KEM_SEED,
        reinterpret_cast<quint8*>(buffer.data()), static_cast<size_t>(buffer.size()), &seed_length);
    SecureByteArray seed(std::move(buffer));

    if (result != 1)
    {
        LOG(ERROR) << "EVP_PKEY_get_octet_string_param failed";
        return SecureByteArray();
    }

    if (seed_length != static_cast<size_t>(kSeedSize))
    {
        LOG(ERROR) << "Invalid seed size:" << seed_length;
        return SecureByteArray();
    }

    return seed;
}

//--------------------------------------------------------------------------------------------------
QByteArray MlkemKeyPair::publicKey() const
{
    if (!pkey_)
    {
        LOG(ERROR) << "Invalid key pair";
        return QByteArray();
    }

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

    if (public_key.size() != static_cast<qsizetype>(public_key_length))
    {
        LOG(ERROR) << "Invalid public key size";
        return QByteArray();
    }

    return public_key;
}

//--------------------------------------------------------------------------------------------------
SecureByteArray MlkemKeyPair::decapsulate(const QByteArray& ciphertext) const
{
    if (!pkey_)
    {
        LOG(ERROR) << "Invalid key pair";
        return SecureByteArray();
    }

    if (ciphertext.isEmpty())
    {
        LOG(ERROR) << "Empty ciphertext";
        return SecureByteArray();
    }

    EVP_PKEY_CTX_ptr ctx(EVP_PKEY_CTX_new_from_pkey(nullptr, pkey_.get(), nullptr));
    if (!ctx)
    {
        LOG(ERROR) << "EVP_PKEY_CTX_new_from_pkey failed";
        return SecureByteArray();
    }

    if (EVP_PKEY_decapsulate_init(ctx.get(), nullptr) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_decapsulate_init failed";
        return SecureByteArray();
    }

    const quint8* ciphertext_data = reinterpret_cast<const quint8*>(ciphertext.constData());
    const size_t ciphertext_length = static_cast<size_t>(ciphertext.size());
    size_t secret_length = 0;

    if (EVP_PKEY_decapsulate(ctx.get(), nullptr, &secret_length, ciphertext_data, ciphertext_length) != 1)
    {
        LOG(ERROR) << "EVP_PKEY_decapsulate failed (size:" << ciphertext.size() << ")";
        return SecureByteArray();
    }

    if (!secret_length)
    {
        LOG(ERROR) << "Invalid secret size";
        return SecureByteArray();
    }

    QByteArray secret;
    secret.resize(static_cast<qsizetype>(secret_length));

    const int result = EVP_PKEY_decapsulate(ctx.get(), reinterpret_cast<quint8*>(secret.data()),
        &secret_length, ciphertext_data, ciphertext_length);
    SecureByteArray shared_secret(std::move(secret));

    if (result != 1)
    {
        LOG(ERROR) << "EVP_PKEY_decapsulate failed (size:" << ciphertext.size() << ")";
        return SecureByteArray();
    }

    if (shared_secret.size() != static_cast<qsizetype>(secret_length))
    {
        LOG(ERROR) << "Invalid secret size";
        return SecureByteArray();
    }

    return shared_secret;
}
