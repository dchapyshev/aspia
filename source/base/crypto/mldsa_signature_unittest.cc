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

#include "base/crypto/mldsa_signature.h"

#include <gtest/gtest.h>

#include "base/crypto/generic_hash.h"
#include "base/crypto/secure_byte_array.h"

namespace {

// The seed of key generation test tcId62 of ML-DSA-87 in the test data of OpenSSL and the SHA-256
// of its public key.
const char kPrivateKey1[] = "b7744534d2d6c61b0e7456992fdf09b80233342da5726a4257bbf15b9ac061e9";
const char kPublicKeyHash1[] = "7cf769fef69060821f11992c6dc7e586c1ceef3823a6ee9fd8945b84ed0dc5c4";

const char kPrivateKey2[] = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

//--------------------------------------------------------------------------------------------------
SecureByteArray privateKey(const char* hex)
{
    return SecureByteArray(QByteArray::fromHex(hex));
}

} // namespace

TEST(MldsaSignature, KnownPrivateKeyGivesTheKnownPublicKey)
{
    QByteArray public_key = MldsaSignature::publicKey(privateKey(kPrivateKey1));
    ASSERT_EQ(public_key.size(), MldsaSignature::kPublicKeySize);
    EXPECT_EQ(GenericHash::hash(GenericHash::SHA256, public_key).toHex(), QByteArray(kPublicKeyHash1));

    EXPECT_TRUE(MldsaSignature::publicKey(SecureByteArray()).isEmpty());
    EXPECT_TRUE(MldsaSignature::publicKey(privateKey("b7744534d2d6c61b")).isEmpty());
}

TEST(MldsaSignature, SignatureIsVerified)
{
    QByteArray public_key = MldsaSignature::publicKey(privateKey(kPrivateKey1));
    QByteArray data("{ \"format\": 1 }");

    QByteArray signature = MldsaSignature::create(privateKey(kPrivateKey1), data);
    EXPECT_EQ(signature.size(), MldsaSignature::kSignatureSize);
    EXPECT_TRUE(MldsaSignature::verify(public_key, data, signature));

    signature = MldsaSignature::create(privateKey(kPrivateKey1), QByteArray());
    EXPECT_TRUE(MldsaSignature::verify(public_key, QByteArray(), signature));
}

TEST(MldsaSignature, ModifiedData)
{
    QByteArray public_key = MldsaSignature::publicKey(privateKey(kPrivateKey1));
    QByteArray data("{ \"format\": 1 }");

    QByteArray signature = MldsaSignature::create(privateKey(kPrivateKey1), data);
    ASSERT_TRUE(MldsaSignature::verify(public_key, data, signature));

    data[3] = data[3] + 1;
    EXPECT_FALSE(MldsaSignature::verify(public_key, data, signature));

    EXPECT_FALSE(MldsaSignature::verify(public_key, QByteArray(), signature));
}

TEST(MldsaSignature, ModifiedSignature)
{
    QByteArray public_key = MldsaSignature::publicKey(privateKey(kPrivateKey1));
    QByteArray data("{ \"format\": 1 }");

    QByteArray signature = MldsaSignature::create(privateKey(kPrivateKey1), data);
    ASSERT_TRUE(MldsaSignature::verify(public_key, data, signature));

    signature[0] = signature[0] + 1;
    EXPECT_FALSE(MldsaSignature::verify(public_key, data, signature));
}

TEST(MldsaSignature, AnotherKey)
{
    QByteArray public_key2 = MldsaSignature::publicKey(privateKey(kPrivateKey2));
    QByteArray data("{ \"format\": 1 }");
    QByteArray signature = MldsaSignature::create(privateKey(kPrivateKey1), data);

    EXPECT_FALSE(MldsaSignature::verify(public_key2, data, signature));
}

TEST(MldsaSignature, InvalidSizes)
{
    QByteArray public_key = MldsaSignature::publicKey(privateKey(kPrivateKey1));
    QByteArray data("{ \"format\": 1 }");
    QByteArray signature = MldsaSignature::create(privateKey(kPrivateKey1), data);

    EXPECT_TRUE(MldsaSignature::create(SecureByteArray(), data).isEmpty());
    EXPECT_TRUE(MldsaSignature::create(privateKey("b7744534d2d6c61b"), data).isEmpty());

    EXPECT_FALSE(MldsaSignature::verify(QByteArray(), data, signature));
    EXPECT_FALSE(MldsaSignature::verify(public_key.chopped(1), data, signature));
    EXPECT_FALSE(MldsaSignature::verify(QByteArray(public_key + "0"), data, signature));

    EXPECT_FALSE(MldsaSignature::verify(public_key, data, QByteArray()));
    EXPECT_FALSE(MldsaSignature::verify(public_key, data, signature.chopped(1)));
    EXPECT_FALSE(MldsaSignature::verify(public_key, data, QByteArray(signature + "0")));
}
