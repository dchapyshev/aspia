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

#include "router/migration_utils.h"

#include <QFileInfo>

#include "base/logging.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/secure_byte_array.h"
#include "base/files/file_util.h"
#include "router/settings.h"

namespace {

const char kHostMlkemPublicKeyFile[] = "host_mlkem.pub";
const char kRelayMlkemPublicKeyFile[] = "relay_mlkem.pub";

//--------------------------------------------------------------------------------------------------
// Returns the seed of a new key pair, whose public key is written to |file_path|.
SecureByteArray createMlkemKey(const QString& file_path)
{
    MlkemKeyPair key_pair = MlkemKeyPair::create();
    if (!key_pair.isValid())
    {
        LOG(ERROR) << "Unable to create ML-KEM key pair";
        return SecureByteArray();
    }

    SecureByteArray seed = key_pair.seed();
    QByteArray public_key = key_pair.publicKey();

    if (seed.isEmpty() || public_key.isEmpty())
    {
        LOG(ERROR) << "Empty ML-KEM keys created";
        return SecureByteArray();
    }

    if (!writeFile(file_path, public_key.toHex()))
    {
        LOG(ERROR) << "Unable to write public key file" << file_path;
        return SecureByteArray();
    }

    LOG(INFO) << "Public key file:" << file_path;
    return seed;
}

} // namespace

//--------------------------------------------------------------------------------------------------
bool isMigrationNeeded()
{
    // A configuration of a router before 3.7.0 has no ML-KEM keys.
    Settings settings;
    if (settings.isEmpty() || settings.hasError())
        return false;

    return !settings.hostMlkemSeed().has_value() || !settings.relayMlkemSeed().has_value() ||
           !settings.clientMlkemSeed().has_value();
}

//--------------------------------------------------------------------------------------------------
bool doMigration()
{
    Settings settings;
    LOG(INFO) << "Migrating configuration" << settings.filePath();

    // The public key files are next to the configuration file.
    const QString directory = QFileInfo(settings.filePath()).absolutePath();

    QStringList written_files;
    bool ok = true;

    if (!settings.hostMlkemSeed().has_value())
    {
        const QString file_path = directory + "/" + kHostMlkemPublicKeyFile;

        SecureByteArray seed = createMlkemKey(file_path);
        ok = !seed.isEmpty();
        if (ok)
        {
            settings.setHostMlkemSeed(seed);
            written_files.append(file_path);
        }
    }

    if (ok && !settings.relayMlkemSeed().has_value())
    {
        const QString file_path = directory + "/" + kRelayMlkemPublicKeyFile;

        SecureByteArray seed = createMlkemKey(file_path);
        ok = !seed.isEmpty();
        if (ok)
        {
            settings.setRelayMlkemSeed(seed);
            written_files.append(file_path);
        }
    }

    if (ok && !settings.clientMlkemSeed().has_value())
    {
        SecureByteArray seed = MlkemKeyPair::create().seed();
        ok = !seed.isEmpty();
        if (ok)
            settings.setClientMlkemSeed(seed);
        else
            LOG(ERROR) << "Unable to create ML-KEM key pair for clients";
    }

    if (ok && !settings.sync())
    {
        LOG(ERROR) << "Unable to write configuration file" << settings.filePath();
        ok = false;
    }

    if (!ok)
    {
        // A public key whose seed did not get into the configuration matches no key of the router.
        for (const QString& file_path : std::as_const(written_files))
            QFile::remove(file_path);
    }

    return ok;
}
