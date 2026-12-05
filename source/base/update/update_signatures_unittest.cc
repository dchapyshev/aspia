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

#include <gtest/gtest.h>

#include "base/crypto/generic_hash.h"
#include "base/crypto/secure_byte_array.h"

namespace {

// The seed of key generation test tcId62 of ML-DSA-87 in the test data of OpenSSL, followed by
// the private key of test vector 1 of RFC 8032.
const char kPrivateKey1[] =
    "b7744534d2d6c61b0e7456992fdf09b80233342da5726a4257bbf15b9ac061e9"
    "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";

const char kPrivateKey2[] =
    "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
    "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb";

const QByteArray kData("{ \"format\": 1 }");

//--------------------------------------------------------------------------------------------------
SecureByteArray privateKey(const char* hex)
{
    return SecureByteArray(QByteArray::fromHex(hex));
}

//--------------------------------------------------------------------------------------------------
QByteArray publicKey(const char* hex)
{
    return UpdateSignatures::publicKey(privateKey(hex));
}

//--------------------------------------------------------------------------------------------------
QString keyId(const QByteArray& public_key)
{
    return QString::fromLatin1(GenericHash::hash(GenericHash::SHA256, public_key).toHex());
}

//--------------------------------------------------------------------------------------------------
QJsonArray entries(const UpdateSignatures& signatures)
{
    return QJsonDocument::fromJson(signatures.toJson()).object().value("signatures").toArray();
}

//--------------------------------------------------------------------------------------------------
// The entry sign() makes for |kData| with the key of |hex|, with the scheme and the key it names
// replaced.
QJsonObject entry(int scheme, const QString& key, const char* hex)
{
    UpdateSignatures signatures;
    EXPECT_TRUE(signatures.sign(privateKey(hex), kData));

    QJsonObject object = entries(signatures).first().toObject();
    object.insert("scheme", scheme);
    object.insert("key", key);
    return object;
}

//--------------------------------------------------------------------------------------------------
QByteArray file(const QJsonArray& signatures)
{
    QJsonObject root;
    root.insert("format", 1);
    root.insert("signatures", signatures);
    return QJsonDocument(root).toJson();
}

//--------------------------------------------------------------------------------------------------
bool verifyEntry(const QJsonObject& object, const QByteArray& public_key)
{
    std::optional<UpdateSignatures> signatures = UpdateSignatures::fromJson(file({ object }));
    return signatures && signatures->verify({ public_key }, kData);
}

} // namespace

//--------------------------------------------------------------------------------------------------
TEST(UpdateSignaturesTest, PublicKeyIsTheKeysOfBothAlgorithms)
{
    SecureByteArray private_key = privateKey(kPrivateKey1);

    QByteArray public_key = UpdateSignatures::publicKey(private_key);
    EXPECT_EQ(public_key,
              MldsaSignature::publicKey(
                  SecureByteArray(private_key.constData(), MldsaSignature::kPrivateKeySize)) +
              Ed25519Signature::publicKey(
                  SecureByteArray(private_key.constData() + MldsaSignature::kPrivateKeySize,
                                  Ed25519Signature::kPrivateKeySize)));

    EXPECT_TRUE(UpdateSignatures::publicKey(SecureByteArray()).isEmpty());
    EXPECT_TRUE(UpdateSignatures::publicKey(
        SecureByteArray(private_key.constData(), MldsaSignature::kPrivateKeySize)).isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateSignaturesTest, SignedDataIsVerified)
{
    UpdateSignatures signatures;
    ASSERT_TRUE(signatures.sign(privateKey(kPrivateKey1), kData));

    std::optional<UpdateSignatures> read = UpdateSignatures::fromJson(signatures.toJson());
    ASSERT_TRUE(read);

    EXPECT_TRUE(read->verify({ publicKey(kPrivateKey1) }, kData));
    EXPECT_TRUE(read->verify({ publicKey(kPrivateKey2), publicKey(kPrivateKey1) }, kData));
    EXPECT_FALSE(read->verify({ publicKey(kPrivateKey1) }, QByteArray("{ \"format\": 2 }")));
    EXPECT_FALSE(read->verify({ publicKey(kPrivateKey2) }, kData));
    EXPECT_FALSE(read->verify({}, kData));

    EXPECT_FALSE(signatures.sign(SecureByteArray(), kData));
}

//--------------------------------------------------------------------------------------------------
// Each of the two signatures of scheme 2 is checked, so a broken or missing one fails the entry.
TEST(UpdateSignaturesTest, BothSignaturesAreChecked)
{
    QByteArray public_key = publicKey(kPrivateKey1);
    QJsonObject good = entry(2, keyId(public_key), kPrivateKey1);
    ASSERT_TRUE(verifyEntry(good, public_key));

    for (const char* field : { "mldsa87", "ed25519" })
    {
        QByteArray signature = QByteArray::fromBase64(good.value(field).toString().toLatin1());
        signature[0] = signature[0] + 1;

        QJsonObject modified = good;
        modified.insert(field, QString::fromLatin1(signature.toBase64()));
        EXPECT_FALSE(verifyEntry(modified, public_key)) << field;

        QJsonObject missing = good;
        missing.remove(field);
        EXPECT_FALSE(verifyEntry(missing, public_key)) << field;

        QJsonObject broken = good;
        broken.insert(field, "not base64!");
        EXPECT_FALSE(verifyEntry(broken, public_key)) << field;
    }
}

//--------------------------------------------------------------------------------------------------
// Each signature is checked with its own part of the key.
TEST(UpdateSignaturesTest, PartsOfAnotherKeyAreRefused)
{
    QByteArray public_key1 = publicKey(kPrivateKey1);
    QByteArray public_key2 = publicKey(kPrivateKey2);

    QByteArray mldsa_of_another_key = public_key2.first(MldsaSignature::kPublicKeySize) +
                                      public_key1.sliced(MldsaSignature::kPublicKeySize);
    EXPECT_FALSE(verifyEntry(entry(2, keyId(mldsa_of_another_key), kPrivateKey1), mldsa_of_another_key));

    QByteArray ed25519_of_another_key = public_key1.first(MldsaSignature::kPublicKeySize) +
                                        public_key2.sliced(MldsaSignature::kPublicKeySize);
    EXPECT_FALSE(verifyEntry(entry(2, keyId(ed25519_of_another_key), kPrivateKey1),
                             ed25519_of_another_key));
}

//--------------------------------------------------------------------------------------------------
// An Ed25519 key a server of its own was set up with before 3.7.0 checks nothing.
TEST(UpdateSignaturesTest, Ed25519KeyAloneIsRefused)
{
    QByteArray public_key = publicKey(kPrivateKey1);
    QByteArray ed25519_public_key = public_key.sliced(MldsaSignature::kPublicKeySize);

    EXPECT_FALSE(verifyEntry(entry(2, keyId(ed25519_public_key), kPrivateKey1), ed25519_public_key));
}

//--------------------------------------------------------------------------------------------------
// A file that changed is signed again, and the old signature of the same key goes away.
TEST(UpdateSignaturesTest, SignatureOfTheSameKeyIsReplaced)
{
    QByteArray new_data("{ \"format\": 1, \"updates\": [] }");

    UpdateSignatures signatures;
    ASSERT_TRUE(signatures.sign(privateKey(kPrivateKey1), kData));
    ASSERT_TRUE(signatures.sign(privateKey(kPrivateKey1), new_data));

    EXPECT_EQ(entries(signatures).size(), 1);
    EXPECT_TRUE(signatures.verify({ publicKey(kPrivateKey1) }, new_data));
    EXPECT_FALSE(signatures.verify({ publicKey(kPrivateKey1) }, kData));
}

//--------------------------------------------------------------------------------------------------
// While a key is replaced, a file carries the signatures of both keys.
TEST(UpdateSignaturesTest, SignaturesOfOtherKeysAreKept)
{
    UpdateSignatures signatures;
    ASSERT_TRUE(signatures.sign(privateKey(kPrivateKey1), kData));
    ASSERT_TRUE(signatures.sign(privateKey(kPrivateKey2), kData));

    std::optional<UpdateSignatures> read = UpdateSignatures::fromJson(signatures.toJson());
    ASSERT_TRUE(read);

    EXPECT_EQ(entries(*read).size(), 2);
    EXPECT_TRUE(read->verify({ publicKey(kPrivateKey1) }, kData));
    EXPECT_TRUE(read->verify({ publicKey(kPrivateKey2) }, kData));
}

//--------------------------------------------------------------------------------------------------
// A signature of a scheme this version does not know is not checked, and it stays in the file when
// the file is signed again.
TEST(UpdateSignaturesTest, UnknownSchemeIsIgnoredAndKept)
{
    QByteArray public_key = publicKey(kPrivateKey1);

    std::optional<UpdateSignatures> signatures =
        UpdateSignatures::fromJson(file({ entry(3, keyId(public_key), kPrivateKey1) }));
    ASSERT_TRUE(signatures);
    EXPECT_FALSE(signatures->verify({ public_key }, kData));

    ASSERT_TRUE(signatures->sign(privateKey(kPrivateKey1), kData));
    EXPECT_EQ(entries(*signatures).size(), 2);
    EXPECT_TRUE(signatures->verify({ public_key }, kData));
}

//--------------------------------------------------------------------------------------------------
// A signature is checked only with the key it names.
TEST(UpdateSignaturesTest, SignatureOfAnotherKeyIdIsNotChecked)
{
    QByteArray public_key1 = publicKey(kPrivateKey1);

    EXPECT_FALSE(verifyEntry(entry(2, keyId(publicKey(kPrivateKey2)), kPrivateKey1), public_key1));
    EXPECT_TRUE(verifyEntry(entry(2, keyId(public_key1), kPrivateKey1), public_key1));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateSignaturesTest, FileOfUnknownFormatIsRefused)
{
    EXPECT_FALSE(UpdateSignatures::fromJson(QByteArray()));
    EXPECT_FALSE(UpdateSignatures::fromJson("2:AAAA"));
    EXPECT_FALSE(UpdateSignatures::fromJson("[]"));
    EXPECT_FALSE(UpdateSignatures::fromJson(R"({ "signatures": [] })"));
    EXPECT_FALSE(UpdateSignatures::fromJson(R"({ "format": 2, "signatures": [] })"));
    EXPECT_TRUE(UpdateSignatures::fromJson(R"({ "format": 1, "signatures": [] })"));
}

//--------------------------------------------------------------------------------------------------
TEST(UpdateSignaturesTest, FileWithTooManySignaturesIsRefused)
{
    QJsonObject unknown;
    unknown.insert("scheme", 3);

    QJsonArray signatures;
    for (int i = 0; i < 8; ++i)
        signatures.append(unknown);

    EXPECT_TRUE(UpdateSignatures::fromJson(file(signatures)));

    signatures.append(unknown);
    EXPECT_FALSE(UpdateSignatures::fromJson(file(signatures)));
}

//--------------------------------------------------------------------------------------------------
// A file is not signed into one with more signatures than an application reads.
TEST(UpdateSignaturesTest, SignatureOverTheLimitIsRefused)
{
    QJsonObject unknown;
    unknown.insert("scheme", 3);

    QJsonArray full;
    for (int i = 0; i < 8; ++i)
        full.append(unknown);

    std::optional<UpdateSignatures> signatures = UpdateSignatures::fromJson(file(full));
    ASSERT_TRUE(signatures);
    EXPECT_FALSE(signatures->sign(privateKey(kPrivateKey1), kData));
    EXPECT_EQ(entries(*signatures).size(), 8);

    // The signature of the same key is replaced, so the file stays within the limit.
    full.replace(0, entry(2, keyId(publicKey(kPrivateKey1)), kPrivateKey1));

    signatures = UpdateSignatures::fromJson(file(full));
    ASSERT_TRUE(signatures);
    EXPECT_TRUE(signatures->sign(privateKey(kPrivateKey1), kData));
    EXPECT_EQ(entries(*signatures).size(), 8);
    EXPECT_TRUE(signatures->verify({ publicKey(kPrivateKey1) }, kData));
}
