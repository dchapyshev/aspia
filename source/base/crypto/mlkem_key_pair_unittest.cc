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

#include <gtest/gtest.h>

#include "base/crypto/generic_hash.h"
#include "base/crypto/secure_byte_array.h"

TEST(MlkemKeyPair, SharedSecret)
{
    MlkemKeyPair key_pair = MlkemKeyPair::create();
    ASSERT_TRUE(key_pair.isValid());

    QByteArray public_key = key_pair.publicKey();
    EXPECT_EQ(public_key.size(), 1568);

    QByteArray ciphertext;
    SecureByteArray secret1 = MlkemKeyPair::encapsulate(public_key, &ciphertext);
    EXPECT_EQ(secret1.size(), 32);
    EXPECT_EQ(ciphertext.size(), 1568);

    SecureByteArray secret2 = key_pair.decapsulate(ciphertext);
    EXPECT_FALSE(secret2.isEmpty());
    EXPECT_TRUE(secret1 == secret2);
}

TEST(MlkemKeyPair, Unique)
{
    MlkemKeyPair key_pair1 = MlkemKeyPair::create();
    ASSERT_TRUE(key_pair1.isValid());

    MlkemKeyPair key_pair2 = MlkemKeyPair::create();
    ASSERT_TRUE(key_pair2.isValid());

    EXPECT_TRUE(key_pair1.publicKey() != key_pair2.publicKey());

    QByteArray ciphertext1;
    SecureByteArray secret1 = MlkemKeyPair::encapsulate(key_pair1.publicKey(), &ciphertext1);
    ASSERT_FALSE(secret1.isEmpty());

    QByteArray ciphertext2;
    SecureByteArray secret2 = MlkemKeyPair::encapsulate(key_pair1.publicKey(), &ciphertext2);
    ASSERT_FALSE(secret2.isEmpty());

    EXPECT_TRUE(ciphertext1 != ciphertext2);
    EXPECT_TRUE(secret1 != secret2);

    EXPECT_TRUE(key_pair1.decapsulate(ciphertext1) == secret1);
    EXPECT_TRUE(key_pair1.decapsulate(ciphertext2) == secret2);
    EXPECT_TRUE(key_pair2.decapsulate(ciphertext1) != secret1);
}

TEST(MlkemKeyPair, FromSeed)
{
    MlkemKeyPair key_pair = MlkemKeyPair::create();
    ASSERT_TRUE(key_pair.isValid());

    SecureByteArray seed = key_pair.seed();
    EXPECT_EQ(seed.size(), 64);

    MlkemKeyPair restored = MlkemKeyPair::fromSeed(seed);
    ASSERT_TRUE(restored.isValid());

    EXPECT_TRUE(restored.seed() == seed);
    EXPECT_TRUE(restored.publicKey() == key_pair.publicKey());

    QByteArray ciphertext;
    SecureByteArray secret = MlkemKeyPair::encapsulate(key_pair.publicKey(), &ciphertext);
    ASSERT_FALSE(secret.isEmpty());

    EXPECT_TRUE(restored.decapsulate(ciphertext) == secret);
}

// Key generation vector 0 of ML-KEM-1024, the one OpenSSL and BoringSSL keep in their test data.
// The seed is d || z, and the public key of 1568 bytes is compared by its SHA-256.
TEST(MlkemKeyPair, KnownSeedGivesTheKnownPublicKey)
{
    const SecureByteArray seed(QByteArray::fromHex(
        "7c9935a0b07694aa0c6d10e4db6b1add2fd81a25ccb148032dcd739936737f2d"
        "8626ed79d451140800e03b59b956f8210e556067407d13dc90fa9e8b872bfb8f"));

    MlkemKeyPair key_pair = MlkemKeyPair::fromSeed(seed);
    ASSERT_TRUE(key_pair.isValid());

    const QByteArray public_key = key_pair.publicKey();
    EXPECT_EQ(public_key.size(), 1568);
    EXPECT_EQ(GenericHash::hash(GenericHash::SHA256, public_key).toHex(),
              QByteArray("61b95ec8c32ae85ad7a17ae5b9c2dfb083e05f767da3ba9a0a8092ea6b4cbf7a"));
}

TEST(MlkemKeyPair, InvalidSeed)
{
    MlkemKeyPair key_pair = MlkemKeyPair::create();
    ASSERT_TRUE(key_pair.isValid());

    QByteArray seed = key_pair.seed().toByteArray();

    EXPECT_FALSE(MlkemKeyPair::fromSeed(SecureByteArray()).isValid());
    EXPECT_FALSE(MlkemKeyPair::fromSeed(SecureByteArray(seed.left(seed.size() - 1))).isValid());
    EXPECT_FALSE(MlkemKeyPair::fromSeed(SecureByteArray(seed + '\0')).isValid());
}

TEST(MlkemKeyPair, InvalidPublicKey)
{
    MlkemKeyPair key_pair = MlkemKeyPair::create();
    ASSERT_TRUE(key_pair.isValid());

    QByteArray public_key = key_pair.publicKey();
    QByteArray ciphertext("garbage");

    EXPECT_TRUE(MlkemKeyPair::encapsulate(QByteArray(), &ciphertext).isEmpty());
    EXPECT_TRUE(ciphertext.isEmpty());

    EXPECT_TRUE(MlkemKeyPair::encapsulate(public_key.left(public_key.size() - 1), &ciphertext).isEmpty());
    EXPECT_TRUE(ciphertext.isEmpty());

    EXPECT_TRUE(MlkemKeyPair::encapsulate(public_key + '\0', &ciphertext).isEmpty());
    EXPECT_TRUE(ciphertext.isEmpty());

    EXPECT_TRUE(MlkemKeyPair::encapsulate(QByteArray(public_key.size(), '\xFF'), &ciphertext).isEmpty());
    EXPECT_TRUE(ciphertext.isEmpty());
}

TEST(MlkemKeyPair, InvalidCiphertext)
{
    MlkemKeyPair key_pair = MlkemKeyPair::create();
    ASSERT_TRUE(key_pair.isValid());

    QByteArray ciphertext;
    SecureByteArray secret = MlkemKeyPair::encapsulate(key_pair.publicKey(), &ciphertext);
    ASSERT_FALSE(secret.isEmpty());

    EXPECT_TRUE(key_pair.decapsulate(QByteArray()).isEmpty());
    EXPECT_TRUE(key_pair.decapsulate(ciphertext.left(ciphertext.size() - 1)).isEmpty());
    EXPECT_TRUE(key_pair.decapsulate(ciphertext + '\0').isEmpty());

    QByteArray tampered = ciphertext;
    tampered[0] = static_cast<char>(tampered[0] ^ 0x01);

    SecureByteArray tampered_secret = key_pair.decapsulate(tampered);
    EXPECT_FALSE(tampered_secret.isEmpty());
    EXPECT_TRUE(tampered_secret != secret);
}

TEST(MlkemKeyPair, Empty)
{
    MlkemKeyPair key_pair;
    EXPECT_FALSE(key_pair.isValid());
    EXPECT_TRUE(key_pair.seed().isEmpty());
    EXPECT_TRUE(key_pair.publicKey().isEmpty());
    EXPECT_TRUE(key_pair.decapsulate(QByteArray(1568, '\0')).isEmpty());

    MlkemKeyPair created = MlkemKeyPair::create();
    ASSERT_TRUE(created.isValid());

    key_pair = std::move(created);
    EXPECT_TRUE(key_pair.isValid());
    EXPECT_FALSE(key_pair.publicKey().isEmpty());
}
