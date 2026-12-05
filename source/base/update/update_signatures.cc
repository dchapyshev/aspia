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

#include "base/update/update_signatures.h"

#include <QJsonObject>

#include "base/logging.h"
#include "base/crypto/generic_hash.h"
#include "base/crypto/secure_byte_array.h"

namespace {

const int kFormat = 1;

// ML-DSA-87 and Ed25519 over the bytes of the file.
const int kMldsaEd25519Scheme = 2;

// The most signatures a file may carry.
const qsizetype kMaxSignatures = 8;

//--------------------------------------------------------------------------------------------------
QString keyId(const QByteArray& public_key)
{
    return QString::fromLatin1(GenericHash::hash(GenericHash::SHA256, public_key).toHex());
}

//--------------------------------------------------------------------------------------------------
SecureByteArray mldsaPrivateKey(const SecureByteArray& private_key)
{
    return SecureByteArray(private_key.constData(), MldsaSignature::kPrivateKeySize);
}

//--------------------------------------------------------------------------------------------------
SecureByteArray ed25519PrivateKey(const SecureByteArray& private_key)
{
    return SecureByteArray(private_key.constData() + MldsaSignature::kPrivateKeySize,
                           Ed25519Signature::kPrivateKeySize);
}

//--------------------------------------------------------------------------------------------------
QByteArray fromBase64(const QJsonValue& value)
{
    QByteArray::FromBase64Result result = QByteArray::fromBase64Encoding(
        value.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!result)
        return QByteArray();

    return *result;
}

} // namespace

//--------------------------------------------------------------------------------------------------
// static
std::optional<UpdateSignatures> UpdateSignatures::fromJson(const QByteArray& buffer)
{
    QJsonParseError error;
    QJsonDocument document = QJsonDocument::fromJson(buffer, &error);
    if (!document.isObject())
    {
        LOG(ERROR) << "Unable to parse JSON:" << error.errorString();
        return std::nullopt;
    }

    QJsonObject root = document.object();
    int format = root.value("format").toInt();
    if (format != kFormat)
    {
        LOG(ERROR) << "Unsupported format:" << format;
        return std::nullopt;
    }

    QJsonArray signatures = root.value("signatures").toArray();
    if (signatures.size() > kMaxSignatures)
    {
        LOG(ERROR) << "Too many signatures:" << signatures.size();
        return std::nullopt;
    }

    UpdateSignatures result;
    result.signatures_ = signatures;
    return result;
}

//--------------------------------------------------------------------------------------------------
QByteArray UpdateSignatures::toJson() const
{
    QJsonObject root;
    root.insert("format", kFormat);
    root.insert("signatures", signatures_);
    return QJsonDocument(root).toJson();
}

//--------------------------------------------------------------------------------------------------
// static
QByteArray UpdateSignatures::publicKey(const SecureByteArray& private_key)
{
    if (private_key.size() != kPrivateKeySize)
    {
        LOG(ERROR) << "Invalid private key size:" << private_key.size();
        return QByteArray();
    }

    QByteArray mldsa_public_key = MldsaSignature::publicKey(mldsaPrivateKey(private_key));
    if (mldsa_public_key.isEmpty())
    {
        LOG(ERROR) << "Unable to derive the ML-DSA-87 public key";
        return QByteArray();
    }

    QByteArray ed25519_public_key = Ed25519Signature::publicKey(ed25519PrivateKey(private_key));
    if (ed25519_public_key.isEmpty())
    {
        LOG(ERROR) << "Unable to derive the Ed25519 public key";
        return QByteArray();
    }

    return mldsa_public_key + ed25519_public_key;
}

//--------------------------------------------------------------------------------------------------
// static
bool UpdateSignatures::isValidPublicKey(const QByteArray& public_key)
{
    return public_key.size() == kPublicKeySize;
}

//--------------------------------------------------------------------------------------------------
bool UpdateSignatures::sign(const SecureByteArray& private_key, const QByteArray& data)
{
    QByteArray public_key = publicKey(private_key);
    if (public_key.isEmpty())
    {
        LOG(ERROR) << "Unable to sign: no public key for the private key";
        return false;
    }

    const QString key = keyId(public_key);

    // The signature this key made before is replaced, the others are kept.
    QJsonArray signatures;
    for (const QJsonValue& value : std::as_const(signatures_))
    {
        QJsonObject entry = value.toObject();
        if (entry.value("scheme").toInt() != kMldsaEd25519Scheme || entry.value("key").toString() != key)
            signatures.append(value);
    }

    if (signatures.size() >= kMaxSignatures)
    {
        LOG(ERROR) << "Unable to sign: the file already has" << signatures.size()
                   << "signatures of other keys";
        return false;
    }

    QByteArray mldsa_signature = MldsaSignature::create(mldsaPrivateKey(private_key), data);
    if (mldsa_signature.isEmpty())
    {
        LOG(ERROR) << "Unable to make the ML-DSA-87 signature";
        return false;
    }

    QByteArray ed25519_signature = Ed25519Signature::create(ed25519PrivateKey(private_key), data);
    if (ed25519_signature.isEmpty())
    {
        LOG(ERROR) << "Unable to make the Ed25519 signature";
        return false;
    }

    QJsonObject entry;
    entry.insert("scheme", kMldsaEd25519Scheme);
    entry.insert("key", key);
    entry.insert("mldsa87", QString::fromLatin1(mldsa_signature.toBase64()));
    entry.insert("ed25519", QString::fromLatin1(ed25519_signature.toBase64()));
    signatures.append(entry);

    signatures_ = signatures;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool UpdateSignatures::verify(const QList<QByteArray>& public_keys, const QByteArray& data) const
{
    for (const QByteArray& public_key : public_keys)
    {
        if (!isValidPublicKey(public_key))
            LOG(ERROR) << "Invalid public key size:" << public_key.size();
    }

    for (const QJsonValue& value : signatures_)
    {
        QJsonObject entry = value.toObject();

        const int scheme = entry.value("scheme").toInt();
        if (scheme != kMldsaEd25519Scheme)
        {
            LOG(INFO) << "Skipping signature of scheme" << scheme;
            continue;
        }

        const QString key = entry.value("key").toString();

        auto public_key = std::ranges::find_if(public_keys, [&key](const QByteArray& candidate)
        {
            return isValidPublicKey(candidate) && keyId(candidate) == key;
        });
        if (public_key == public_keys.cend())
        {
            LOG(INFO) << "Skipping signature of key" << key;
            continue;
        }

        const QByteArray mldsa_signature = fromBase64(entry.value("mldsa87"));
        if (mldsa_signature.isEmpty())
        {
            LOG(ERROR) << "Broken ML-DSA-87 signature of key" << key;
            continue;
        }

        const QByteArray ed25519_signature = fromBase64(entry.value("ed25519"));
        if (ed25519_signature.isEmpty())
        {
            LOG(ERROR) << "Broken Ed25519 signature of key" << key;
            continue;
        }

        const QByteArray mldsa_public_key = public_key->first(MldsaSignature::kPublicKeySize);
        const QByteArray ed25519_public_key = public_key->sliced(MldsaSignature::kPublicKeySize);

        if (!MldsaSignature::verify(mldsa_public_key, data, mldsa_signature))
        {
            LOG(ERROR) << "ML-DSA-87 signature of key" << key << "does not match";
            continue;
        }

        if (!Ed25519Signature::verify(ed25519_public_key, data, ed25519_signature))
        {
            LOG(ERROR) << "Ed25519 signature of key" << key << "does not match";
            continue;
        }

        return true;
    }

    return false;
}
