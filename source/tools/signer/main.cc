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

#include <QDir>
#include <QDirIterator>
#include <QFile>

#include <iostream>

#include "base/logging.h"
#include "base/crypto/random.h"
#include "base/crypto/secure_byte_array.h"
#include "base/files/file_util.h"
#include "base/update/update_signatures.h"

namespace {

const char kManifestFilter[] = "*.json";

// An Ed25519 key writes <file>.sig for the applications before 3.7.0, a key of ML-DSA-87 and Ed25519
// writes its signature into <file>.signatures.
const char kSignatureSuffix[] = ".sig";
const char kSignaturesSuffix[] = ".signatures";

// The version that begins <file>.sig, followed by a colon and the Ed25519 signature in base64.
const char kLegacyFormat[] = "1";

//--------------------------------------------------------------------------------------------------
void printUsage()
{
    std::cout << "Signs the files of a release with the key the applications carry." << std::endl
              << std::endl
              << "  aspia_signer genkey <private-key>    creates a key and prints its public half"
              << std::endl
              << "  aspia_signer sign <private-key> <file>...    writes a signature next to each"
              << " file"
              << std::endl
              << "  aspia_signer signdir <private-key> <directory>...    signs every json file"
              << " under the directory"
              << std::endl
              << "  aspia_signer verify <public-key> <file>...    checks the signature of each file"
              << std::endl
              << "  aspia_signer verifydir <public-key> <directory>...    checks every json file"
              << " under the directory"
              << std::endl
              << std::endl
              << "A private key is a file. A public key is the key itself in hex or a file holding"
              << " the private key it belongs to."
              << std::endl
              << "A key of ML-DSA-87 and Ed25519 writes and checks its signature in"
              << " <file>.signatures, the signatures of other keys there are kept. An Ed25519 key"
              << " of the applications before 3.7.0 writes and checks <file>.sig."
              << std::endl;
}

//--------------------------------------------------------------------------------------------------
QByteArray legacySignatureFile(const QByteArray& signature)
{
    return QByteArray(kLegacyFormat) + ':' + signature.toBase64();
}

//--------------------------------------------------------------------------------------------------
QByteArray legacySignature(const QByteArray& signature_file)
{
    QByteArray buffer = signature_file.trimmed();

    qsizetype separator = buffer.indexOf(':');
    if (separator < 0 || buffer.first(separator) != kLegacyFormat)
    {
        std::cerr << "Signature file of another version" << std::endl;
        return QByteArray();
    }

    return QByteArray::fromBase64(buffer.sliced(separator + 1));
}

//--------------------------------------------------------------------------------------------------
SecureByteArray readKey(const QString& file_path)
{
    QByteArray buffer;
    if (!readFile(file_path, &buffer))
    {
        std::cerr << "Unable to read key file" << std::endl;
        return SecureByteArray();
    }

    SecureByteArray key(QByteArray::fromHex(buffer.trimmed()));
    if (key.size() != Ed25519Signature::kPrivateKeySize && key.size() != UpdateSignatures::kPrivateKeySize)
    {
        std::cerr << "Key file does not hold a key" << std::endl;
        return SecureByteArray();
    }

    return key;
}

//--------------------------------------------------------------------------------------------------
// What is checked against is the public key. The private key is taken when it is at hand, so that
// the same file works for signing and for checking, and a published release is checked with nothing
// but the key the applications carry.
QByteArray readPublicKey(const QString& key)
{
    if (QFile::exists(key))
    {
        SecureByteArray private_key = readKey(key);
        if (private_key.isEmpty())
            return QByteArray();

        if (private_key.size() == Ed25519Signature::kPrivateKeySize)
            return Ed25519Signature::publicKey(private_key);

        return UpdateSignatures::publicKey(private_key);
    }

    const QByteArray hex = key.toLatin1().toLower();
    QByteArray public_key = QByteArray::fromHex(hex);
    if (public_key.toHex() != hex || (public_key.size() != Ed25519Signature::kPublicKeySize &&
                                      !UpdateSignatures::isValidPublicKey(public_key)))
    {
        std::cerr << "Argument is neither a key file nor a public key" << std::endl;
        return QByteArray();
    }

    return public_key;
}

//--------------------------------------------------------------------------------------------------
bool genKey(const QString& file_path)
{
    if (QFile::exists(file_path))
    {
        std::cerr << "File already exists. A key is never replaced, it is kept forever."
                  << std::endl;
        return false;
    }

    SecureByteArray private_key(Random::byteArray(UpdateSignatures::kPrivateKeySize));

    QByteArray public_key = UpdateSignatures::publicKey(private_key);
    if (public_key.isEmpty())
    {
        std::cerr << "Unable to derive public key" << std::endl;
        return false;
    }

    if (!writeFile(file_path, private_key.toByteArray().toHex()))
    {
        std::cerr << "Unable to write key file" << std::endl;
        return false;
    }

    QFile::setPermissions(file_path, QFile::ReadOwner | QFile::WriteOwner);

    std::cout << "Public key: " << public_key.toHex().toStdString() << std::endl;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool sign(const SecureByteArray& private_key, const QString& file_path)
{
    QByteArray data;
    if (!readFile(file_path, &data))
    {
        std::cerr << "Unable to read file" << std::endl;
        return false;
    }

    const bool legacy = private_key.size() == Ed25519Signature::kPrivateKeySize;
    const QString signature_path = file_path + (legacy ? kSignatureSuffix : kSignaturesSuffix);

    QByteArray signature_file;

    if (legacy)
    {
        QByteArray signature = Ed25519Signature::create(private_key, data);
        if (signature.isEmpty())
        {
            std::cerr << "Unable to sign file" << std::endl;
            return false;
        }

        signature_file = legacySignatureFile(signature);
    }
    else
    {
        UpdateSignatures signatures;

        if (QFile::exists(signature_path))
        {
            QByteArray buffer;
            std::optional<UpdateSignatures> existing;

            if (readFile(signature_path, &buffer))
                existing = UpdateSignatures::fromJson(buffer);

            if (!existing)
            {
                std::cerr << "Unable to read signature file" << std::endl;
                return false;
            }

            signatures = *existing;
        }

        if (!signatures.sign(private_key, data))
        {
            std::cerr << "Unable to sign file" << std::endl;
            return false;
        }

        signature_file = signatures.toJson();
    }

    if (!writeFile(signature_path, signature_file))
    {
        std::cerr << "Unable to write signature file" << std::endl;
        return false;
    }

    std::cout << signature_path.toStdString() << std::endl;
    return true;
}

//--------------------------------------------------------------------------------------------------
QStringList manifestPaths(const QString& dir_path)
{
    QStringList file_paths;

    QDirIterator iterator(dir_path, { kManifestFilter }, QDir::Files, QDirIterator::Subdirectories);
    while (iterator.hasNext())
        file_paths.append(iterator.next());

    file_paths.sort();
    return file_paths;
}

//--------------------------------------------------------------------------------------------------
bool signDirectory(const SecureByteArray& private_key, const QString& dir_path)
{
    const QStringList file_paths = manifestPaths(dir_path);
    if (file_paths.isEmpty())
    {
        std::cerr << "No files to sign in directory" << std::endl;
        return false;
    }

    bool result = true;

    for (const QString& file_path : file_paths)
        result &= sign(private_key, file_path);

    return result;
}

//--------------------------------------------------------------------------------------------------
bool verify(const QByteArray& public_key, const QString& file_path)
{
    QByteArray data;
    if (!readFile(file_path, &data))
    {
        std::cerr << "Unable to read file" << std::endl;
        return false;
    }

    const bool legacy = public_key.size() == Ed25519Signature::kPublicKeySize;

    QByteArray signature;
    if (!readFile(file_path + (legacy ? kSignatureSuffix : kSignaturesSuffix), &signature))
    {
        std::cerr << "Unable to read signature file" << std::endl;
        return false;
    }

    bool verified;

    if (legacy)
    {
        verified = Ed25519Signature::verify(public_key, data, legacySignature(signature));
    }
    else
    {
        std::optional<UpdateSignatures> signatures = UpdateSignatures::fromJson(signature);
        verified = signatures && signatures->verify({ public_key }, data);
    }

    if (!verified)
    {
        std::cout << file_path.toStdString() << " NOT SIGNED BY THIS KEY" << std::endl;
        return false;
    }

    std::cout << file_path.toStdString() << " ok" << std::endl;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool verifyDirectory(const QByteArray& public_key, const QString& dir_path)
{
    const QStringList file_paths = manifestPaths(dir_path);
    if (file_paths.isEmpty())
    {
        std::cerr << "No files to check in directory" << std::endl;
        return false;
    }

    bool result = true;

    for (const QString& file_path : file_paths)
        result &= verify(public_key, file_path);

    return result;
}

} // namespace

//--------------------------------------------------------------------------------------------------
int main(int argc, char* argv[])
{
    LoggingSettings settings;
    settings.destination = LOG_TO_STDOUT;
    initLogging(settings);

    QStringList arguments;
    for (int i = 1; i < argc; ++i)
        arguments.append(QString::fromLocal8Bit(argv[i]));

    if (arguments.size() < 2)
    {
        printUsage();
        return 1;
    }

    QString command = arguments.takeFirst();
    QString key_path = arguments.takeFirst();

    if (command == "genkey")
    {
        if (!arguments.isEmpty())
        {
            printUsage();
            return 1;
        }

        return genKey(key_path) ? 0 : 1;
    }

    if (arguments.isEmpty())
    {
        printUsage();
        return 1;
    }

    bool result = true;

    if (command == "sign")
    {
        SecureByteArray private_key = readKey(key_path);
        if (private_key.isEmpty())
            return 1;

        for (const QString& file_path : arguments)
            result &= sign(private_key, file_path);
    }
    else if (command == "signdir")
    {
        SecureByteArray private_key = readKey(key_path);
        if (private_key.isEmpty())
            return 1;

        for (const QString& dir_path : arguments)
            result &= signDirectory(private_key, dir_path);
    }
    else if (command == "verify")
    {
        QByteArray public_key = readPublicKey(key_path);
        if (public_key.isEmpty())
            return 1;

        for (const QString& file_path : arguments)
            result &= verify(public_key, file_path);
    }
    else if (command == "verifydir")
    {
        QByteArray public_key = readPublicKey(key_path);
        if (public_key.isEmpty())
            return 1;

        for (const QString& dir_path : arguments)
            result &= verifyDirectory(public_key, dir_path);
    }
    else
    {
        printUsage();
        return 1;
    }

    return result ? 0 : 1;
}
