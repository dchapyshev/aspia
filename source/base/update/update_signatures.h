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

#ifndef BASE_UPDATE_UPDATE_SIGNATURES_H
#define BASE_UPDATE_UPDATE_SIGNATURES_H

#include <QJsonArray>

#include "base/crypto/ed25519_signature.h"
#include "base/crypto/mldsa_signature.h"

class SecureByteArray;

// The signatures of a file on the update server, kept in <file>.signatures. A file may be signed in
// several schemes and with several keys, and it is good when one of the signatures is.
//
// Scheme 2 signs with ML-DSA-87 and Ed25519 at once, and its signature is good when both are. Its
// private key is the seed of ML-DSA-87 followed by the private key of Ed25519, its public key is the
// public key of ML-DSA-87 followed by the one of Ed25519.
class UpdateSignatures
{
public:
    static constexpr qsizetype kPrivateKeySize =
        MldsaSignature::kPrivateKeySize + Ed25519Signature::kPrivateKeySize;
    static constexpr qsizetype kPublicKeySize =
        MldsaSignature::kPublicKeySize + Ed25519Signature::kPublicKeySize;

    // No value when |buffer| is not a file of signatures in a format we know.
    static std::optional<UpdateSignatures> fromJson(const QByteArray& buffer);
    QByteArray toJson() const;

    // The public key of scheme 2 that matches |private_key|. An empty array is returned when it
    // could not be derived.
    static QByteArray publicKey(const SecureByteArray& private_key);

    // True when |public_key| is a public key of scheme 2.
    static bool isValidPublicKey(const QByteArray& public_key);

    // Signs |data| in scheme 2 with |private_key| in place of the signature this key made before.
    // False when the signature could not be made or the file would carry more signatures than it may.
    bool sign(const SecureByteArray& private_key, const QByteArray& data);

    // True when one of the signatures is the one a key of |public_keys| makes for |data|.
    bool verify(const QList<QByteArray>& public_keys, const QByteArray& data) const;

private:
    QJsonArray signatures_;
};

#endif // BASE_UPDATE_UPDATE_SIGNATURES_H
