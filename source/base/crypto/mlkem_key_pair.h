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

#ifndef BASE_CRYPTO_MLKEM_KEY_PAIR_H
#define BASE_CRYPTO_MLKEM_KEY_PAIR_H

#include <QByteArray>

#include "base/crypto/openssl_util.h"

class SecureByteArray;

class MlkemKeyPair final
{
public:
    MlkemKeyPair();
    MlkemKeyPair(MlkemKeyPair&& other) noexcept;
    MlkemKeyPair& operator=(MlkemKeyPair&& other) noexcept;
    ~MlkemKeyPair();

    static MlkemKeyPair create();
    static MlkemKeyPair fromSeed(const SecureByteArray& seed);
    static SecureByteArray encapsulate(const QByteArray& public_key, QByteArray* ciphertext);

    bool isValid() const;
    SecureByteArray seed() const;
    QByteArray publicKey() const;
    SecureByteArray decapsulate(const QByteArray& ciphertext) const;

private:
    explicit MlkemKeyPair(EVP_PKEY_ptr&& pkey) noexcept;

    EVP_PKEY_ptr pkey_;

    Q_DISABLE_COPY(MlkemKeyPair)
};

#endif // BASE_CRYPTO_MLKEM_KEY_PAIR_H
