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

#include "base/update/update_checker.h"

#include <QHash>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>

#include <gtest/gtest.h>

#include <memory>

#include "base/build_config.h"
#include "base/version_constants.h"
#include "base/crypto/generic_hash.h"
#include "base/crypto/secure_byte_array.h"
#include "base/update/update_signatures.h"

namespace {

// The update server is a set of static files, so the tests are served by one: it answers the paths
// it was given and 404 to everything else.
class FileServer final : public QTcpServer
{
public:
    explicit FileServer(const QHash<QString, QByteArray>& files)
        : files_(files)
    {
        EXPECT_TRUE(listen(QHostAddress::LocalHost));
    }

    QString url() const { return QString("http://127.0.0.1:%1").arg(serverPort()); }

protected:
    void incomingConnection(qintptr handle) final
    {
        QTcpSocket* socket = new QTcpSocket(this);
        if (!socket->setSocketDescriptor(handle))
        {
            delete socket;
            return;
        }

        connect(socket, &QTcpSocket::readyRead, this, [this, socket]()
        {
            QByteArray request = socket->readAll();
            if (!request.contains("\r\n\r\n"))
                return;

            QList<QByteArray> parts = request.split(' ');
            QString path = parts.size() > 1 ? QString::fromLatin1(parts[1]) : QString();

            auto file = files_.constFind(path);
            QByteArray body = file != files_.constEnd() ? *file : QByteArray();
            const char* status = file != files_.constEnd() ? "200 OK" : "404 Not Found";

            QByteArray answer = QByteArray("HTTP/1.1 ") + status + "\r\n"
                "Content-Type: application/json\r\n"
                "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                "Connection: close\r\n\r\n" + body;

            socket->write(answer);
            socket->disconnectFromHost();
        });

        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }

private:
    const QHash<QString, QByteArray> files_;
};

//--------------------------------------------------------------------------------------------------
// A release ahead of this build, so what the rules offer is always an update.
QVersionNumber nextVersion()
{
    return QVersionNumber(kCurrentVersion.majorVersion(), kCurrentVersion.minorVersion(),
                          kCurrentVersion.microVersion() + 1);
}

//--------------------------------------------------------------------------------------------------
QByteArray rules()
{
    return QString(R"({
        "format": 1,
        "targets": { "latest": "%1" },
        "updates": [ { "source": "%2", "target": "@latest" } ]
    })").arg(nextVersion().toString(), kCurrentVersion.toString()).toUtf8();
}

//--------------------------------------------------------------------------------------------------
// Every platform the release is built for, so the answer does not depend on where the test runs.
QByteArray manifest()
{
    QString files = R"([ { "format": "%1", "file": "%2",
        "sha256": "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08" } ])";

    QString version = nextVersion().toString();
    QString msi = files.arg("msi", "aspia-host.msi");
    QString deb = files.arg("deb", "aspia-host.deb");
    QString pkg = files.arg("pkg", "aspia-host.pkg");
    QString apk = files.arg("apk", "aspia-host.apk");

    return QString(R"({
        "format": 1,
        "version": "%1",
        "description": "A new version of the program.",
        "path": "https://files.aspia.net/beta/%1",
        "packages": {
            "host": {
                "windows": { "x86_64": %2, "x86": %2, "arm64": %2 },
                "linux":   { "x86_64": %3, "arm64": %3 },
                "macosx":  { "x86_64": %4, "arm64": %4 },
                "android": { "arm64": %5, "arm": %5 }
            }
        }
    })").arg(version, msi, deb, pkg, apk).toUtf8();
}

//--------------------------------------------------------------------------------------------------
// The key of the tests. The seed of ML-DSA-87 and test vector 1 of RFC 8032, section 7.1.
SecureByteArray privateKey()
{
    return SecureByteArray(QByteArray::fromHex(
        "b7744534d2d6c61b0e7456992fdf09b80233342da5726a4257bbf15b9ac061e9"
        "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"));
}

//--------------------------------------------------------------------------------------------------
// The real server holds a signature next to every file, and so does the one of the tests.
QHash<QString, QByteArray> withSignatures(const QHash<QString, QByteArray>& files)
{
    QHash<QString, QByteArray> result;

    for (auto it = files.constBegin(); it != files.constEnd(); ++it)
    {
        UpdateSignatures signatures;
        EXPECT_TRUE(signatures.sign(privateKey(), it.value()));

        result.insert(it.key(), it.value());
        result.insert(it.key() + ".signatures", signatures.toJson());
    }

    return result;
}

//--------------------------------------------------------------------------------------------------
std::unique_ptr<UpdateChecker> checkerFor(const FileServer& server,
                                          const QString& channel = kStableUpdateChannel)
{
    std::unique_ptr<UpdateChecker> checker = std::make_unique<UpdateChecker>(channel, "host");

    checker->setServer(server.url());
    checker->setPublicKeys({ UpdateSignatures::publicKey(privateKey()) });
    return checker;
}

} // namespace

//--------------------------------------------------------------------------------------------------
// The whole check: the rules name a version, the manifest of that version names a file for this
// platform, and the answer carries what the download needs.
TEST(UpdateCheckerTest, UpdateIsOffered)
{
    FileServer server(withSignatures(
        { { "/stable.json", rules() },
          { QString("/versions/%1.json").arg(nextVersion().toString()), manifest() } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(spy.wait(15000));
    EXPECT_TRUE(failed.isEmpty());

    UpdateInfo update_info = spy.takeFirst().at(0).value<UpdateInfo>();

    ASSERT_TRUE(update_info.isValid());
    EXPECT_EQ(update_info.version(), nextVersion());
    EXPECT_EQ(update_info.description(), QString("A new version of the program."));
    // The test server is not the official one, so it is a mirror and keeps the files itself.
    EXPECT_TRUE(update_info.url().startsWith(server.url() + "/files/" + nextVersion().toString() + "/"));
    EXPECT_EQ(update_info.sha256().size(), 64);
}

//--------------------------------------------------------------------------------------------------
// Each channel reads its own rules, while the manifests are shared. A name that is not a channel of
// ours reads the stable rules, which this server does not have.
TEST(UpdateCheckerTest, ChannelReadsItsOwnRules)
{
    FileServer server(withSignatures(
        { { "/beta.json", rules() },
          { QString("/versions/%1.json").arg(nextVersion().toString()), manifest() } }));

    std::unique_ptr<UpdateChecker> beta = checkerFor(server, kBetaUpdateChannel);
    QSignalSpy beta_finished(beta.get(), &UpdateChecker::sig_checkFinished);

    beta->start();

    ASSERT_TRUE(beta_finished.wait(15000));
    EXPECT_EQ(beta_finished.takeFirst().at(0).value<UpdateInfo>().version(), nextVersion());

    std::unique_ptr<UpdateChecker> unknown = checkerFor(server, "nightly");
    QSignalSpy unknown_failed(unknown.get(), &UpdateChecker::sig_checkFailed);

    unknown->start();

    ASSERT_TRUE(unknown_failed.wait(15000));
}

//--------------------------------------------------------------------------------------------------
// No rule for this version is the usual answer of a server that has nothing to offer, not a
// failure, and the manifest is not read at all.
TEST(UpdateCheckerTest, VersionWithoutRuleIsNotOffered)
{
    QByteArray empty_rules = R"({ "format": 1, "targets": {}, "updates": [] })";

    FileServer server(withSignatures({ { "/stable.json", empty_rules } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(spy.wait(15000));
    EXPECT_TRUE(failed.isEmpty());
    EXPECT_FALSE(spy.takeFirst().at(0).value<UpdateInfo>().isValid());
}

//--------------------------------------------------------------------------------------------------
// A release built for other platforms: the rules offer it, the manifest has no file for this one.
TEST(UpdateCheckerTest, ReleaseWithoutFilesIsNotOffered)
{
    QByteArray other = QString(R"({
        "format": 1,
        "version": "%1",
        "packages": { "client": {} }
    })").arg(nextVersion().toString()).toUtf8();

    FileServer server(withSignatures(
        { { "/stable.json", rules() },
          { QString("/versions/%1.json").arg(nextVersion().toString()), other } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);

    checker->start();

    ASSERT_TRUE(spy.wait(15000));
    EXPECT_FALSE(spy.takeFirst().at(0).value<UpdateInfo>().isValid());
}

//--------------------------------------------------------------------------------------------------
// A server that answers nothing is a failure of its own: the user is told the check did not
// happen, rather than that there are no updates.
TEST(UpdateCheckerTest, UnreadableServerFails)
{
    FileServer server({});

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// The manifest named by the rules is missing: the release is not there, whatever the rules say.
TEST(UpdateCheckerTest, MissingManifestFails)
{
    FileServer server(withSignatures({ { "/stable.json", rules() } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// A file the server answers without a signature next to it is refused.
TEST(UpdateCheckerTest, UnsignedFileFails)
{
    FileServer server({ { "/stable.json", rules() } });

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// A signature is worth something only when it is ours.
TEST(UpdateCheckerTest, FileSignedByAnotherKeyFails)
{
    SecureByteArray another_key(QByteArray::fromHex(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
        "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb"));

    UpdateSignatures signatures;
    ASSERT_TRUE(signatures.sign(another_key, rules()));

    FileServer server({ { "/stable.json", rules() },
                        { "/stable.json.signatures", signatures.toJson() } });

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// A signature of version 1 is taken neither from <file>.sig nor from <file>.signatures, even with the
// Ed25519 key a server of its own was set up with before.
TEST(UpdateCheckerTest, VersionOneSignatureFails)
{
    SecureByteArray ed25519_key(QByteArray::fromHex(
        "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"));
    QByteArray public_key = Ed25519Signature::publicKey(ed25519_key);
    QByteArray signature = Ed25519Signature::create(ed25519_key, rules());

    QByteArray signatures = QString(R"({
        "format": 1,
        "signatures": [ { "scheme": 1, "key": "%1", "signature": "%2" } ]
    })").arg(QString::fromLatin1(GenericHash::hash(GenericHash::SHA256, public_key).toHex()),
             QString::fromLatin1(signature.toBase64())).toUtf8();

    FileServer server({ { "/stable.json", rules() },
                        { "/stable.json.sig", "1:" + signature.toBase64() },
                        { "/stable.json.signatures", signatures } });

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    checker->setPublicKeys({ public_key });

    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// The manifest is signed, but not in the shape it arrives in.
TEST(UpdateCheckerTest, ModifiedManifestFails)
{
    QString manifest_path = QString("/versions/%1.json").arg(nextVersion().toString());

    QHash<QString, QByteArray> files = withSignatures(
        { { "/stable.json", rules() },
          { manifest_path, manifest() } });

    files[manifest_path] = QByteArray(manifest()).replace("A new version", "Another version");

    FileServer server(files);

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// The rules name a label that is not there. Nothing can be offered, but that is a mistake in the
// published file and the user is told the check did not happen.
TEST(UpdateCheckerTest, RulesWithUnknownLabelFail)
{
    QByteArray broken_rules = QByteArray(rules()).replace("@latest", "@lastest");
    ASSERT_NE(broken_rules, rules());

    FileServer server(withSignatures({ { "/stable.json", broken_rules } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// The rules and the manifest disagree about which release this is. Both are signed, so it is a
// broken publication rather than something to pass off as an absence of updates.
TEST(UpdateCheckerTest, ManifestOfAnotherVersionFails)
{
    QVersionNumber other(nextVersion().majorVersion(), nextVersion().minorVersion(),
                         nextVersion().microVersion() + 1);

    QByteArray other_manifest = QByteArray(manifest()).replace(
        QString("\"version\": \"%1\"").arg(nextVersion().toString()).toUtf8(),
        QString("\"version\": \"%1\"").arg(other.toString()).toUtf8());
    ASSERT_NE(other_manifest, manifest());

    FileServer server(withSignatures(
        { { "/stable.json", rules() },
          { QString("/versions/%1.json").arg(nextVersion().toString()), other_manifest } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(failed.wait(15000));
    EXPECT_TRUE(spy.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// The version the rules offer is the maximum one itself.
TEST(UpdateCheckerTest, UpdateUpToMaximumIsOffered)
{
    FileServer server(withSignatures(
        { { "/stable.json", rules() },
          { QString("/versions/%1.json").arg(nextVersion().toString()), manifest() } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    checker->setMaximumVersion(nextVersion());

    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(spy.wait(15000));
    EXPECT_TRUE(failed.isEmpty());
    EXPECT_EQ(spy.takeFirst().at(0).value<UpdateInfo>().version(), nextVersion());
}

//--------------------------------------------------------------------------------------------------
// The manifest of the maximum version is there, but the rules of the channel do not offer it.
TEST(UpdateCheckerTest, UpdateNewerThanMaximumIsNotOffered)
{
    QVersionNumber newer(nextVersion().majorVersion(), nextVersion().minorVersion(),
                         nextVersion().microVersion() + 1);

    QByteArray newer_rules = QByteArray(rules()).replace(
        QString("\"latest\": \"%1\"").arg(nextVersion().toString()).toUtf8(),
        QString("\"latest\": \"%1\"").arg(newer.toString()).toUtf8());
    ASSERT_NE(newer_rules, rules());

    FileServer server(withSignatures(
        { { "/stable.json", newer_rules },
          { QString("/versions/%1.json").arg(nextVersion().toString()), manifest() } }));

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    checker->setMaximumVersion(nextVersion());

    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(spy.wait(15000));
    EXPECT_TRUE(failed.isEmpty());
    EXPECT_FALSE(spy.takeFirst().at(0).value<UpdateInfo>().isValid());
}

//--------------------------------------------------------------------------------------------------
// The server has no files, so an answer without a failure means it was not asked.
TEST(UpdateCheckerTest, MaximumNotNewerThanCurrentVersionIsNotChecked)
{
    FileServer server({});

    std::unique_ptr<UpdateChecker> checker = checkerFor(server);
    checker->setMaximumVersion(kCurrentVersion);

    QSignalSpy spy(checker.get(), &UpdateChecker::sig_checkFinished);
    QSignalSpy failed(checker.get(), &UpdateChecker::sig_checkFailed);

    checker->start();

    ASSERT_TRUE(spy.wait(15000));
    EXPECT_TRUE(failed.isEmpty());
    EXPECT_FALSE(spy.takeFirst().at(0).value<UpdateInfo>().isValid());
}
