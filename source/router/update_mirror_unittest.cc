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

#include "router/update_mirror.h"

#include <QEventLoop>
#include <QHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <gtest/gtest.h>

#include "base/build_config.h"
#include "base/time_types.h"
#include "base/version_constants.h"
#include "base/crypto/generic_hash.h"
#include "base/crypto/secure_byte_array.h"
#include "base/update/update_signatures.h"

namespace {

const char kMsi[] = "msi package";
const char kDeb[] = "deb package";

class FileServer final : public QTcpServer
{
public:
    FileServer()
    {
        EXPECT_TRUE(listen(QHostAddress::LocalHost));
    }

    QString url() const { return QString("http://127.0.0.1:%1").arg(serverPort()); }
    void addFile(const QString& path, const QByteArray& data) { files_.insert(path, data); }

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
            // The request may come in pieces, so it stays in the socket until its headers are whole.
            if (!socket->peek(socket->bytesAvailable()).contains("\r\n\r\n"))
                return;

            QByteArray request = socket->readAll();

            QList<QByteArray> parts = request.split(' ');
            QString path = parts.size() > 1 ? QString::fromLatin1(parts[1]) : QString();

            auto file = files_.constFind(path);
            QByteArray body = file != files_.constEnd() ? *file : QByteArray();
            const char* status = file != files_.constEnd() ? "200 OK" : "404 Not Found";

            QByteArray answer = QByteArray("HTTP/1.1 ") + status + "\r\n"
                "Content-Type: application/octet-stream\r\n"
                "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                "Connection: close\r\n\r\n" + body;

            socket->write(answer);
            socket->disconnectFromHost();
        });

        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }

private:
    QHash<QString, QByteArray> files_;
};

//--------------------------------------------------------------------------------------------------
// The seed of ML-DSA-87 and test vector 1 of RFC 8032, section 7.1.
SecureByteArray privateKey()
{
    return SecureByteArray(QByteArray::fromHex(
        "b7744534d2d6c61b0e7456992fdf09b80233342da5726a4257bbf15b9ac061e9"
        "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"));
}

//--------------------------------------------------------------------------------------------------
// Another seed of ML-DSA-87 and test vector 2 of RFC 8032, section 7.1.
SecureByteArray otherPrivateKey()
{
    return SecureByteArray(QByteArray::fromHex(
        "5f1e8a3c27d09b64e1f2a8c3d4b5e6f708192a3b4c5d6e7f8091a2b3c4d5e6f7"
        "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb"));
}

//--------------------------------------------------------------------------------------------------
QString sha256(const QByteArray& data)
{
    return QString::fromLatin1(GenericHash::hash(GenericHash::SHA256, data).toHex());
}

//--------------------------------------------------------------------------------------------------
QByteArray rulesJson(const QString& latest)
{
    return QString(R"({
        "format": 1,
        "targets": { "latest": "%1" },
        "updates": [ { "source": "3.5.1", "target": "@latest" } ]
    })").arg(latest).toUtf8();
}

//--------------------------------------------------------------------------------------------------
QByteArray barrierRulesJson()
{
    return R"({
        "format": 1,
        "targets": { "latest": "3.6.0" },
        "updates": [
            { "source": "3.3.0", "target": "3.3.5" },
            { "source": "3.3.5", "target": "@latest" }
        ]
    })";
}

//--------------------------------------------------------------------------------------------------
QByteArray manifestJson(const QString& version, const QString& path = "https://aspia.org/download",
                        const QString& channel = "stable")
{
    return QString(R"({
        "format": 1,
        "version": "%1",
        "channel": "%5",
        "path": "%4",
        "packages": {
            "host": {
                "windows": { "x86_64": [ { "format": "msi", "file": "host.msi", "sha256": "%2" } ] },
                "linux": { "x86_64": [ { "format": "deb", "file": "host.deb", "sha256": "%3" } ] }
            }
        }
    })").arg(version, sha256(kMsi), sha256(kDeb), path, channel).toUtf8();
}

//--------------------------------------------------------------------------------------------------
QByteArray macManifestJson(
    const QString& x86_64_file, const QString& x86_64_sha256, const QString& arm64_file, const QString& arm64_sha256)
{
    return QString(R"({
        "format": 1,
        "version": "3.6.0",
        "path": "https://aspia.org/download",
        "packages": {
            "host": {
                "macosx": {
                    "x86_64": [ { "format": "pkg", "file": "%1", "sha256": "%2" } ],
                    "arm64": [ { "format": "pkg", "file": "%3", "sha256": "%4" } ]
                }
            }
        }
    })").arg(x86_64_file, x86_64_sha256, arm64_file, arm64_sha256).toUtf8();
}

//--------------------------------------------------------------------------------------------------
std::vector<std::string> versionNames(const QList<QVersionNumber>& versions)
{
    std::vector<std::string> names;
    for (const QVersionNumber& version : versions)
        names.emplace_back(version.toString().toStdString());

    return names;
}

//--------------------------------------------------------------------------------------------------
QString versionAfterRouter()
{
    return QVersionNumber(
        kCurrentVersion.majorVersion(), kCurrentVersion.minorVersion(), kCurrentVersion.microVersion() + 1).toString();
}

} // namespace

class UpdateMirrorTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(temp_dir_.isValid());
    }

    void writeFile(const QString& path, const QByteArray& data)
    {
        const QString file_path = temp_dir_.path() + '/' + path;
        ASSERT_TRUE(QDir().mkpath(QFileInfo(file_path).absolutePath()));

        QFile file(file_path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(data), data.size());
    }

    void writeSigned(const QString& path, const QByteArray& data, const SecureByteArray& private_key = privateKey())
    {
        writeFile(path, data);

        UpdateSignatures signatures;
        ASSERT_TRUE(signatures.sign(private_key, data));
        writeFile(path + ".signatures", signatures.toJson());
    }

    void serveSigned(const QString& path, const QByteArray& data, const SecureByteArray& private_key = privateKey())
    {
        UpdateSignatures signatures;
        ASSERT_TRUE(signatures.sign(private_key, data));

        server_.addFile('/' + path, data);
        server_.addFile('/' + path + ".signatures", signatures.toJson());
    }

    void serveRelease(const QString& version, const QString& channel = "stable")
    {
        serveSigned("versions/" + version + ".json",
                    manifestJson(version, "https://aspia.org/download", channel));
        server_.addFile("/files/" + version + "/host.msi", kMsi);
        server_.addFile("/files/" + version + "/host.deb", kDeb);
    }

    void writeRelease(const QString& version, const QString& channel = "stable")
    {
        writeSigned("versions/" + version + ".json",
                    manifestJson(version, "https://aspia.org/download", channel));
        writeFile("files/" + version + "/host.msi", kMsi);
        writeFile("files/" + version + "/host.deb", kDeb);
    }

    UpdateMirror mirror() const
    {
        return UpdateMirror(temp_dir_.path(), server_.url(), { UpdateSignatures::publicKey(privateKey()) }, channel_);
    }

    std::vector<std::string> downloadedVersions(const QString& channel)
    {
        UpdateMirror update_mirror = mirror();

        download_succeeded_ = false;

        QEventLoop loop;
        QObject::connect(&update_mirror, &UpdateMirror::sig_downloadFinished, &loop, [&](bool succeeded)
        {
            download_succeeded_ = succeeded;
            loop.quit();
        });
        QTimer::singleShot(Seconds(30), &loop, &QEventLoop::quit);

        update_mirror.download();
        if (update_mirror.isDownloading())
            loop.exec();

        EXPECT_FALSE(update_mirror.isDownloading());
        download_state_ = update_mirror.downloadState();
        return versionNames(update_mirror.readyVersions(channel));
    }

    QByteArray readFile(const QString& path) const
    {
        QFile file(temp_dir_.path() + '/' + path);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    }

    std::vector<std::string> readyVersions(const QString& channel) const
    {
        UpdateMirror update_mirror = mirror();
        update_mirror.findReadyReleases();
        return versionNames(update_mirror.readyVersions(channel));
    }

    std::vector<std::string> offeredVersions(const QString& channel) const
    {
        UpdateMirror update_mirror = mirror();
        update_mirror.findReadyReleases();
        return versionNames(update_mirror.offeredVersions(channel));
    }

    bool exists(const QString& path) const
    {
        return QFileInfo::exists(temp_dir_.path() + '/' + path);
    }

    QTemporaryDir temp_dir_;
    FileServer server_;
    QString channel_ = kStableUpdateChannel;
    bool download_succeeded_ = false;
    proto::router::UpdateDownload download_state_;
};

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, EmptyDirectoryOffersNothing)
{
    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_TRUE(update_mirror.readyVersions(kStableUpdateChannel).empty());
    EXPECT_TRUE(update_mirror.readyVersions(kBetaUpdateChannel).empty());
    EXPECT_TRUE(update_mirror.readyVersions(kAlphaUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ChannelLeadsToItsReleases)
{
    channel_ = kBetaUpdateChannel;

    writeSigned("stable.json", barrierRulesJson());
    writeSigned("beta.json", rulesJson("3.6.1"));
    writeRelease("3.3.5");
    writeRelease("3.6.0");
    writeRelease("3.6.1");

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_EQ(versionNames(update_mirror.readyVersions(kStableUpdateChannel)),
              (std::vector<std::string>{ "3.3.5", "3.6.0" }));
    EXPECT_EQ(versionNames(update_mirror.readyVersions(kBetaUpdateChannel)),
              (std::vector<std::string>{ "3.6.1" }));
    EXPECT_EQ(versionNames(update_mirror.readyVersions(kAlphaUpdateChannel)),
              (std::vector<std::string>{ "3.6.1" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ReleaseIsOfferedToChannelsItIsReleasedInto)
{
    channel_ = kBetaUpdateChannel;

    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("beta.json", rulesJson("3.6.1"));
    writeRelease("3.6.0");
    writeRelease("3.6.1", "beta");

    EXPECT_EQ(offeredVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(offeredVersions(kBetaUpdateChannel), (std::vector<std::string>{ "3.6.0", "3.6.1" }));
    EXPECT_EQ(offeredVersions(kAlphaUpdateChannel), (std::vector<std::string>{ "3.6.0", "3.6.1" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ReleaseStaysOfferedAfterRulesGoPastIt)
{
    writeSigned("stable.json", rulesJson("3.6.1"));
    writeRelease("3.6.0");
    writeRelease("3.6.1");

    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.1" }));
    EXPECT_EQ(offeredVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0", "3.6.1" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ReleaseWithoutChannelIsOfferedToNobody)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeRelease("3.6.0", "nightly");

    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));

    for (QLatin1StringView channel : kUpdateChannels)
        EXPECT_TRUE(offeredVersions(channel).empty()) << channel.data();
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, IncompleteVersionHoldsBackNewerOffers)
{
    writeSigned("stable.json", barrierRulesJson());
    writeSigned("versions/3.3.5.json", manifestJson("3.3.5"));
    writeRelease("3.3.0");
    writeRelease("3.6.0");

    EXPECT_EQ(offeredVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.3.0" }));

    writeFile("files/3.3.5/host.msi", kMsi);
    writeFile("files/3.3.5/host.deb", kDeb);
    EXPECT_EQ(offeredVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.3.0", "3.3.5", "3.6.0" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, NothingIsOfferedWithoutRules)
{
    writeRelease("3.6.0");
    EXPECT_TRUE(offeredVersions(kStableUpdateChannel).empty());

    writeFile("stable.json", rulesJson("3.6.0"));
    EXPECT_TRUE(offeredVersions(kStableUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, IncompleteVersionHoldsBackHigherOnes)
{
    writeSigned("stable.json", barrierRulesJson());
    writeSigned("versions/3.3.5.json", manifestJson("3.3.5"));
    writeFile("files/3.3.5/host.msi", kMsi);
    writeRelease("3.6.0");

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    writeFile("files/3.3.5/host.deb", kDeb);
    writeFile("files/3.6.0/host.deb", "broken");

    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.3.5" }));

    writeFile("files/3.6.0/host.deb", kDeb);

    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.3.5", "3.6.0" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, RulesWithoutOurSignatureAreNotRead)
{
    writeRelease("3.6.0");

    writeFile("stable.json", rulesJson("3.6.0"));
    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    writeSigned("stable.json", rulesJson("3.6.0"), otherPrivateKey());
    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    writeSigned("stable.json", rulesJson("3.6.0"));
    writeFile("stable.json", rulesJson("3.6.1"));
    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    writeSigned("stable.json", rulesJson("3.6.0"));
    writeFile("stable.json.signatures", "{}");
    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    writeSigned("stable.json", rulesJson("3.6.0"));
    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, RulesWithUnknownLabelAreNotRead)
{
    writeSigned("stable.json", R"({
        "format": 1,
        "targets": { "latest": "3.6.0" },
        "updates": [ { "source": "3.5.1", "target": "@stable" } ]
    })");
    writeRelease("3.6.0");

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, TooLargeRulesAreNotRead)
{
    QByteArray rules = rulesJson("3.6.0");
    rules.append(QByteArray(1024 * 1024 - rules.size() + 1, ' '));
    writeSigned("stable.json", rules);
    writeRelease("3.6.0");

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, EmptyRulesAreNotRead)
{
    writeSigned("stable.json", QByteArray());
    writeRelease("3.6.0");

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ManifestOfAnotherVersionIsNotRead)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("versions/3.6.0.json", manifestJson("3.5.1"));
    writeFile("files/3.6.0/host.msi", kMsi);
    writeFile("files/3.6.0/host.deb", kDeb);

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
// Hosts refuse a manifest without a path, so its release is not ready, its installers in place as they are.
TEST_F(UpdateMirrorTest, ManifestWithoutPathIsNotRead)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeFile("files/3.6.0/host.msi", kMsi);
    writeFile("files/3.6.0/host.deb", kDeb);

    for (const QString& path : { QString(), QString("/") })
    {
        writeSigned("versions/3.6.0.json", manifestJson("3.6.0", path));
        EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty()) << path.toStdString();
    }

    writeSigned("versions/3.6.0.json", manifestJson("3.6.0"));
    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ManifestWithBrokenFileIsNotRead)
{
    const QString msi_sha256 = sha256(kMsi);
    const QString deb_sha256 = sha256(kDeb);

    writeSigned("stable.json", rulesJson("3.6.0"));
    writeFile("files/3.6.0/host.pkg", kMsi);

    // The files the names with a path lead to are in place with the sha256 of the manifest, so nothing but
    // the name itself keeps such a manifest from being read.
    writeFile("files/host.pkg", kMsi);
    writeFile("files/3.6.0/files/host.pkg", kMsi);

    const QByteArray manifests[] =
    {
        macManifestJson("", msi_sha256, "host.pkg", msi_sha256),
        macManifestJson("..", msi_sha256, "host.pkg", msi_sha256),
        macManifestJson("../host.pkg", msi_sha256, "host.pkg", msi_sha256),
        macManifestJson("..\\\\host.pkg", msi_sha256, "host.pkg", msi_sha256),
        macManifestJson("files/host.pkg", msi_sha256, "host.pkg", msi_sha256),
        macManifestJson("host.pkg", "0123", "host.pkg", msi_sha256),
        macManifestJson("host.pkg", msi_sha256, "host.pkg", deb_sha256)
    };

    for (const QByteArray& manifest : manifests)
    {
        writeSigned("versions/3.6.0.json", manifest);
        EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty()) << manifest.toStdString();
    }

    writeSigned("versions/3.6.0.json", macManifestJson("host.pkg", msi_sha256, "host.pkg", msi_sha256));
    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, MissingOrDamagedInstallerHoldsBackRelease)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("versions/3.6.0.json", manifestJson("3.6.0"));
    writeFile("files/3.6.0/host.msi", kMsi);

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    writeFile("files/3.6.0/host.deb", "another package");
    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    writeFile("files/3.6.0/host.deb", kDeb);
    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
}

//--------------------------------------------------------------------------------------------------
// A release is ready when it is complete, whether or not rules lead to it: an approved version stays
// what hosts are given after the rules go past it.
TEST_F(UpdateMirrorTest, OnlyCompleteReleaseIsReady)
{
    writeRelease("3.6.0");

    writeSigned("versions/3.6.1.json", manifestJson("3.6.1"));
    writeFile("files/3.6.1/host.msi", kMsi);

    writeSigned("versions/3.6.2.json", manifestJson("3.6.2"));
    writeFile("files/3.6.2/host.msi", kMsi);
    writeFile("files/3.6.2/host.deb", "another package");

    writeFile("files/3.6.3/host.msi", kMsi);

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_TRUE(update_mirror.isReady(QVersionNumber(3, 6, 0)));
    EXPECT_FALSE(update_mirror.isReady(QVersionNumber(3, 6, 1)));
    EXPECT_FALSE(update_mirror.isReady(QVersionNumber(3, 6, 2)));
    EXPECT_FALSE(update_mirror.isReady(QVersionNumber(3, 6, 3)));
    EXPECT_FALSE(update_mirror.isReady(QVersionNumber(3, 6, 4)));
}

//--------------------------------------------------------------------------------------------------
// The manifest carries the sha256 of the too large file, so nothing but its size holds the release back.
TEST_F(UpdateMirrorTest, TooLargeInstallerHoldsBackRelease)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeFile("files/3.6.0/host.pkg", kMsi);

    QFile pkg(temp_dir_.path() + "/files/3.6.0/host.pkg");
    ASSERT_TRUE(pkg.resize(256 * 1024 * 1024 + 1));
    ASSERT_TRUE(pkg.open(QIODevice::ReadOnly));

    GenericHash hash(GenericHash::SHA256);
    while (!pkg.atEnd())
        hash.addData(pkg.read(1024 * 1024));
    pkg.close();

    const QString pkg_sha256 = QString::fromLatin1(hash.result().toHex());
    writeSigned("versions/3.6.0.json", macManifestJson("host.pkg", pkg_sha256, "host.pkg", pkg_sha256));

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
// A universal package is listed under both architectures of macOS and is still one file.
TEST_F(UpdateMirrorTest, FileOfSeveralPlatformsIsOneInstaller)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("versions/3.6.0.json", macManifestJson("host.pkg", sha256(kMsi), "host.pkg", sha256(kMsi)));
    writeFile("files/3.6.0/host.pkg", kMsi);

    EXPECT_EQ(readyVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ReleaseWithoutInstallersIsNotReady)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("versions/3.6.0.json", R"({
        "format": 1,
        "version": "3.6.0",
        "path": "https://aspia.org/download",
        "packages": { "client": { "windows": { "x86_64": [] } } }
    })");

    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, MirrorIsDownloadedFromServer)
{
    channel_ = kBetaUpdateChannel;

    serveSigned("stable.json", barrierRulesJson());
    serveSigned("beta.json", rulesJson("3.6.1"));
    serveRelease("3.3.5");
    serveRelease("3.6.0");
    serveRelease("3.6.1");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.3.5", "3.6.0" }));
    EXPECT_EQ(readyVersions(kBetaUpdateChannel), (std::vector<std::string>{ "3.6.1" }));

    EXPECT_EQ(readFile("files/3.6.0/host.msi"), kMsi);
    EXPECT_EQ(readFile("files/3.6.1/host.deb"), kDeb);
    EXPECT_FALSE(exists("alpha.json"));
    EXPECT_FALSE(exists("alpha.json.part"));
}

//--------------------------------------------------------------------------------------------------
// A host is not updated past its router, so the router neither downloads nor offers a version newer than
// itself.
TEST_F(UpdateMirrorTest, VersionNewerThanRouterIsLeftOut)
{
    channel_ = kBetaUpdateChannel;

    serveSigned("stable.json", rulesJson(versionAfterRouter()));
    serveSigned("beta.json", rulesJson("3.6.0"));
    serveRelease("3.6.0");
    serveRelease(versionAfterRouter());

    EXPECT_EQ(downloadedVersions(kBetaUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_TRUE(readyVersions(kStableUpdateChannel).empty());

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    std::optional<QList<QVersionNumber>> stable = update_mirror.channelVersions(kStableUpdateChannel);
    ASSERT_TRUE(stable.has_value());
    EXPECT_TRUE(stable->isEmpty());

    EXPECT_FALSE(exists("versions/" + versionAfterRouter() + ".json"));
    EXPECT_FALSE(exists("files/" + versionAfterRouter() + "/host.msi"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, DownloadedRulesReplaceOldOnes)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeRelease("3.6.0");
    serveSigned("stable.json", rulesJson("3.6.1"));
    serveRelease("3.6.1");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.1" }));
    EXPECT_EQ(readFile("stable.json"), rulesJson("3.6.1"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ManifestOfReleaseMovedToMoreStableChannelIsDownloadedAgain)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeRelease("3.6.0", "beta");
    serveSigned("stable.json", rulesJson("3.6.0"));
    serveRelease("3.6.0");

    EXPECT_TRUE(offeredVersions(kStableUpdateChannel).empty());
    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(offeredVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_FALSE(exists("versions/3.6.0.json.part"));
    EXPECT_FALSE(exists("versions/3.6.0.json.signatures.part"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, RulesOfAnotherKeyAreNotDownloaded)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeRelease("3.6.0");
    serveSigned("stable.json", rulesJson("3.6.1"), otherPrivateKey());
    serveRelease("3.6.1");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(readFile("stable.json"), rulesJson("3.6.0"));
    EXPECT_FALSE(exists("stable.json.part"));
    EXPECT_FALSE(exists("stable.json.signatures.part"));
    EXPECT_FALSE(exists("versions/3.6.1.json"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ManifestOfAnotherVersionIsNotDownloaded)
{
    serveSigned("stable.json", rulesJson("3.6.0"));
    serveSigned("versions/3.6.0.json", manifestJson("3.6.1", server_.url() + "/3.6.0"));
    server_.addFile("/files/3.6.0/host.msi", kMsi);
    server_.addFile("/files/3.6.0/host.deb", kDeb);

    EXPECT_TRUE(downloadedVersions(kStableUpdateChannel).empty());
    EXPECT_FALSE(exists("versions/3.6.0.json"));
    EXPECT_FALSE(exists("versions/3.6.0.json.part"));
    EXPECT_FALSE(exists("files/3.6.0/host.msi"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, DamagedInstallerIsNotDownloaded)
{
    serveSigned("stable.json", rulesJson("3.6.0"));
    serveRelease("3.6.0");
    server_.addFile("/files/3.6.0/host.msi", "another package");

    EXPECT_TRUE(downloadedVersions(kStableUpdateChannel).empty());
    EXPECT_FALSE(exists("files/3.6.0/host.msi"));
    EXPECT_FALSE(exists("files/3.6.0/host.msi.part"));
    EXPECT_EQ(readFile("files/3.6.0/host.deb"), kDeb);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, MissingFilesAreDownloadedAgain)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("versions/3.6.0.json", manifestJson("3.6.0", server_.url() + "/3.6.0"));
    writeFile("files/3.6.0/host.msi", "another package");
    serveSigned("stable.json", rulesJson("3.6.0"));
    serveRelease("3.6.0");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(readFile("files/3.6.0/host.msi"), kMsi);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ServerWithoutFilesKeepsMirror)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeRelease("3.6.0");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(readFile("stable.json"), rulesJson("3.6.0"));
    EXPECT_FALSE(exists("stable.json.part"));
    EXPECT_FALSE(exists("beta.json.part"));
}

//--------------------------------------------------------------------------------------------------
// The router checks again soon when a check did not go through, so the mirror tells whether it did.
TEST_F(UpdateMirrorTest, DownloadTellsWhetherItWentThrough)
{
    serveSigned("stable.json", rulesJson("3.6.0"));

    EXPECT_TRUE(downloadedVersions(kStableUpdateChannel).empty());
    EXPECT_FALSE(download_succeeded_);

    serveRelease("3.6.0");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_TRUE(download_succeeded_);

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_TRUE(download_succeeded_);
}

//--------------------------------------------------------------------------------------------------
// A download starts with the rules of the channel and their signatures.
TEST_F(UpdateMirrorTest, DownloadStateTellsFileBeingDownloaded)
{
    serveSigned("stable.json", rulesJson("3.6.0"));

    UpdateMirror update_mirror = mirror();
    EXPECT_EQ(update_mirror.downloadState().state(), proto::router::UpdateDownload::STATE_UNKNOWN);

    update_mirror.download();
    EXPECT_EQ(update_mirror.downloadState().state(), proto::router::UpdateDownload::STATE_CHECKING);
    EXPECT_EQ(update_mirror.downloadState().file_name(), "stable.json");
    EXPECT_EQ(update_mirror.downloadState().file_number(), 1);
    EXPECT_EQ(update_mirror.downloadState().file_count(), 2);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, DownloadStateTellsHowDownloadEnded)
{
    const qint64 start_time = secondsSinceEpoch();

    serveSigned("stable.json", rulesJson("3.6.0"));
    downloadedVersions(kStableUpdateChannel);
    EXPECT_EQ(download_state_.state(), proto::router::UpdateDownload::STATE_FAILED);
    EXPECT_GE(download_state_.finish_time(), start_time);

    serveRelease("3.6.0");
    downloadedVersions(kStableUpdateChannel);
    EXPECT_EQ(download_state_.state(), proto::router::UpdateDownload::STATE_FINISHED);
    EXPECT_GE(download_state_.finish_time(), start_time);
    EXPECT_EQ(download_state_.file_number(), 2);
    EXPECT_EQ(download_state_.file_count(), 2);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, DownloadOfDamagedInstallerDoesNotGoThrough)
{
    serveSigned("stable.json", rulesJson("3.6.0"));
    serveRelease("3.6.0");
    server_.addFile("/files/3.6.0/host.msi", "another package");

    EXPECT_TRUE(downloadedVersions(kStableUpdateChannel).empty());
    EXPECT_FALSE(download_succeeded_);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, LeftoverOfReleaseOutOfRulesDoesNotHoldDownloadBack)
{
    writeFile("files/3.5.1/host.msi", kMsi);
    serveSigned("stable.json", rulesJson("3.6.0"));
    serveRelease("3.6.0");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_TRUE(download_succeeded_);
}

//--------------------------------------------------------------------------------------------------
// What the directory holds is handed out from the start of the first download, not from its end.
TEST_F(UpdateMirrorTest, MirrorIsReadBeforeFirstDownload)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeRelease("3.6.0");

    UpdateMirror update_mirror = mirror();

    QEventLoop loop;
    QObject::connect(&update_mirror, &UpdateMirror::sig_downloadFinished, &loop, &QEventLoop::quit);
    QTimer::singleShot(Seconds(30), &loop, &QEventLoop::quit);

    update_mirror.download();
    ASSERT_TRUE(update_mirror.isDownloading());
    EXPECT_TRUE(update_mirror.isReady(QVersionNumber(3, 6, 0)));

    loop.exec();
    EXPECT_FALSE(update_mirror.isDownloading());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, UnfinishedDownloadsAreRemoved)
{
    writeFile("stable.json.part", "partial");
    writeFile("versions/3.6.0.json.signatures.part", "partial");
    writeFile("files/3.6.0/host.msi.part", "partial");
    writeFile("files/3.6.0/host.deb", kDeb);
    writeFile("versions/readme.txt", "notes");

    EXPECT_TRUE(downloadedVersions(kStableUpdateChannel).empty());

    EXPECT_FALSE(exists("stable.json.part"));
    EXPECT_FALSE(exists("versions/3.6.0.json.signatures.part"));
    EXPECT_FALSE(exists("files/3.6.0/host.msi.part"));
    EXPECT_TRUE(exists("files/3.6.0/host.deb"));
    EXPECT_TRUE(exists("versions/readme.txt"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ReleasesAreFoundInDirectoryAndRules)
{
    writeSigned("stable.json", rulesJson("3.6.1"));
    writeRelease("3.6.0");
    writeFile("files/3.5.1/host.msi", kMsi);
    writeFile("versions/readme.json", "{}");
    writeFile("files/notes/readme.txt", "notes");

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_EQ(versionNames(update_mirror.releaseVersions()), (std::vector<std::string>{ "3.5.1", "3.6.0", "3.6.1" }));
}

//--------------------------------------------------------------------------------------------------
// The rules of a channel that is not taken are not missing, the channel has none.
TEST_F(UpdateMirrorTest, ChannelVersionsTellChannelNotTakenFromUnreadableRules)
{
    channel_ = kBetaUpdateChannel;

    writeSigned("stable.json", barrierRulesJson());
    writeFile("beta.json", rulesJson("3.6.1"));

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    std::optional<QList<QVersionNumber>> stable = update_mirror.channelVersions(kStableUpdateChannel);
    ASSERT_TRUE(stable.has_value());
    EXPECT_EQ(versionNames(*stable), (std::vector<std::string>{ "3.3.5", "3.6.0" }));

    EXPECT_FALSE(update_mirror.channelVersions(kBetaUpdateChannel).has_value());

    std::optional<QList<QVersionNumber>> alpha = update_mirror.channelVersions(kAlphaUpdateChannel);
    ASSERT_TRUE(alpha.has_value());
    EXPECT_TRUE(alpha->isEmpty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ReleaseInDirectoryIsDownloadedAgain)
{
    writeSigned("stable.json", rulesJson("3.6.1"));
    writeSigned("versions/3.6.0.json", manifestJson("3.6.0", server_.url() + "/3.6.0"));
    serveSigned("stable.json", rulesJson("3.6.1"));
    serveRelease("3.6.0");
    serveRelease("3.6.1");

    EXPECT_EQ(downloadedVersions(kStableUpdateChannel), (std::vector<std::string>{ "3.6.1" }));
    EXPECT_EQ(readFile("files/3.6.0/host.msi"), kMsi);
    EXPECT_EQ(readFile("files/3.6.0/host.deb"), kDeb);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, RemovedReleaseLeavesNothing)
{
    writeSigned("stable.json", rulesJson("3.6.1"));
    writeRelease("3.6.0");
    writeRelease("3.6.1");
    writeFile("versions/readme.json", "{}");

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();
    update_mirror.removeRelease(QVersionNumber(3, 6, 0));

    EXPECT_EQ(versionNames(update_mirror.releaseVersions()), (std::vector<std::string>{ "3.6.1" }));
    EXPECT_FALSE(exists("versions/3.6.0.json"));
    EXPECT_FALSE(exists("versions/3.6.0.json.signatures"));
    EXPECT_FALSE(exists("files/3.6.0"));
    EXPECT_TRUE(exists("files/3.6.1/host.msi"));
    EXPECT_TRUE(exists("versions/readme.json"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, TargetVersionFollowsRulesOfChannel)
{
    channel_ = kBetaUpdateChannel;

    writeSigned("stable.json", barrierRulesJson());
    writeFile("beta.json", rulesJson("3.6.1"));

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_EQ(update_mirror.targetVersion(kStableUpdateChannel, QVersionNumber(3, 3, 0)),
              QVersionNumber(3, 3, 5));
    EXPECT_EQ(update_mirror.targetVersion(kStableUpdateChannel, QVersionNumber(3, 3, 5)),
              QVersionNumber(3, 6, 0));
    EXPECT_EQ(update_mirror.targetVersion(kStableUpdateChannel, QVersionNumber(3, 6, 0)),
              QVersionNumber());
    EXPECT_FALSE(update_mirror.targetVersion(kBetaUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
    EXPECT_FALSE(update_mirror.targetVersion(kAlphaUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, ChannelNotTakenGoesByNearestTakenOne)
{
    writeSigned("stable.json", barrierRulesJson());

    {
        UpdateMirror update_mirror = mirror();
        update_mirror.findReadyReleases();

        EXPECT_EQ(update_mirror.targetVersion(kBetaUpdateChannel, QVersionNumber(3, 3, 0)),
                  QVersionNumber(3, 3, 5));
        EXPECT_EQ(update_mirror.targetVersion(kAlphaUpdateChannel, QVersionNumber(3, 3, 5)),
                  QVersionNumber(3, 6, 0));
    }

    channel_ = kBetaUpdateChannel;
    writeSigned("beta.json", rulesJson("3.6.1"));

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_EQ(update_mirror.targetVersion(kAlphaUpdateChannel, QVersionNumber(3, 5, 1)),
              QVersionNumber(3, 6, 1));
    EXPECT_EQ(update_mirror.targetVersion(kAlphaUpdateChannel, QVersionNumber(3, 3, 0)),
              QVersionNumber());
}

//--------------------------------------------------------------------------------------------------
// The rules of a channel the mirror takes are required. Without them the channel and the less stable
// ones are held back, and the more stable ones are not.
TEST_F(UpdateMirrorTest, MissingRulesOfTakenChannelHoldItBack)
{
    channel_ = kBetaUpdateChannel;

    writeSigned("stable.json", rulesJson("3.6.0"));
    writeRelease("3.6.0");

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_EQ(versionNames(update_mirror.readyVersions(kStableUpdateChannel)), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(update_mirror.targetVersion(kStableUpdateChannel, QVersionNumber(3, 5, 1)), QVersionNumber(3, 6, 0));

    EXPECT_FALSE(update_mirror.channelVersions(kBetaUpdateChannel).has_value());
    EXPECT_FALSE(update_mirror.targetVersion(kBetaUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
    EXPECT_FALSE(update_mirror.targetVersion(kAlphaUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
    EXPECT_TRUE(update_mirror.readyVersions(kBetaUpdateChannel).empty());
    EXPECT_TRUE(update_mirror.offeredVersions(kBetaUpdateChannel).empty());
    EXPECT_TRUE(update_mirror.offeredVersions(kAlphaUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
// A less stable channel the mirror takes is held back too, with rules of its own in place.
TEST_F(UpdateMirrorTest, MissingRulesOfTakenChannelHoldBackLessStableTakenOnes)
{
    channel_ = kAlphaUpdateChannel;

    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("alpha.json", rulesJson("3.6.1"));
    writeRelease("3.6.0");
    writeRelease("3.6.1", "alpha");

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_EQ(versionNames(update_mirror.readyVersions(kStableUpdateChannel)), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(update_mirror.targetVersion(kStableUpdateChannel, QVersionNumber(3, 5, 1)), QVersionNumber(3, 6, 0));

    std::optional<QList<QVersionNumber>> alpha = update_mirror.channelVersions(kAlphaUpdateChannel);
    ASSERT_TRUE(alpha.has_value());
    EXPECT_EQ(versionNames(*alpha), (std::vector<std::string>{ "3.6.1" }));

    EXPECT_FALSE(update_mirror.targetVersion(kAlphaUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
    EXPECT_TRUE(update_mirror.readyVersions(kAlphaUpdateChannel).empty());
    EXPECT_TRUE(update_mirror.offeredVersions(kAlphaUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, UnreadableRulesOfTakenChannelHoldBackLessStableTakenOnes)
{
    channel_ = kBetaUpdateChannel;

    writeFile("stable.json", rulesJson("3.6.0"));
    writeSigned("beta.json", rulesJson("3.6.1"));
    writeRelease("3.6.0");
    writeRelease("3.6.1", "beta");

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_FALSE(update_mirror.targetVersion(kStableUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
    EXPECT_FALSE(update_mirror.targetVersion(kBetaUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
    EXPECT_FALSE(update_mirror.targetVersion(kAlphaUpdateChannel, QVersionNumber(3, 5, 1)).has_value());
    EXPECT_TRUE(update_mirror.readyVersions(kBetaUpdateChannel).empty());
    EXPECT_TRUE(update_mirror.offeredVersions(kBetaUpdateChannel).empty());
    EXPECT_TRUE(update_mirror.offeredVersions(kAlphaUpdateChannel).empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, RulesOfChannelNotTakenAreNotRead)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("beta.json", rulesJson("3.6.1"));
    writeRelease("3.6.0");
    writeRelease("3.6.1", "beta");

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    EXPECT_EQ(versionNames(update_mirror.readyVersions(kBetaUpdateChannel)), (std::vector<std::string>{ "3.6.0" }));
    EXPECT_EQ(update_mirror.targetVersion(kBetaUpdateChannel, QVersionNumber(3, 5, 1)), QVersionNumber(3, 6, 0));

    std::optional<QList<QVersionNumber>> beta = update_mirror.channelVersions(kBetaUpdateChannel);
    ASSERT_TRUE(beta.has_value());
    EXPECT_TRUE(beta->isEmpty());

    EXPECT_TRUE(exists("beta.json"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, RulesOfChannelNotTakenAreNotDownloaded)
{
    serveSigned("stable.json", rulesJson("3.6.0"));
    serveSigned("beta.json", rulesJson("3.6.1"));
    serveRelease("3.6.0");
    serveRelease("3.6.1", "beta");

    EXPECT_EQ(downloadedVersions(kBetaUpdateChannel), (std::vector<std::string>{ "3.6.0" }));

    EXPECT_FALSE(exists("beta.json"));
    EXPECT_FALSE(exists("beta.json.part"));
    EXPECT_FALSE(exists("versions/3.6.1.json"));
    EXPECT_FALSE(exists("files/3.6.1/host.msi"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateMirrorTest, InstallerIsFoundForPlatformAndFormat)
{
    writeSigned("stable.json", rulesJson("3.6.0"));
    writeSigned("versions/3.6.0.json", QString(R"({
        "format": 1,
        "version": "3.6.0",
        "path": "https://aspia.org/download",
        "packages": {
            "host": {
                "windows": { "x86_64": [ { "format": "msi", "file": "host.msi", "sha256": "%1" } ] },
                "linux": { "x86_64": [ { "format": "deb", "file": "host.deb", "sha256": "%2" },
                                       { "format": "rpm", "file": "host.rpm", "sha256": "%2" } ] }
            },
            "client": { "windows": { "x86_64": [ { "format": "msi", "file": "client.msi", "sha256": "%1" } ] } },
            "router": { "windows": { "x86_64": [ { "format": "msi", "file": "router.msi", "sha256": "%1" } ] } }
        }
    })").arg(sha256(kMsi), sha256(kDeb)).toUtf8());
    writeFile("files/3.6.0/host.msi", kMsi);
    writeFile("files/3.6.0/host.deb", kDeb);
    writeFile("files/3.6.0/host.rpm", kDeb);
    writeFile("files/3.6.0/router.msi", kMsi);

    UpdateMirror update_mirror = mirror();
    update_mirror.findReadyReleases();

    const QVersionNumber version(3, 6, 0);

    EXPECT_EQ(update_mirror.findInstaller(version, kHostUpdatePackage, "windows", "x86_64", "msi"), "host.msi");
    EXPECT_EQ(update_mirror.findInstaller(version, kHostUpdatePackage, "linux", "x86_64", "rpm"), "host.rpm");
    EXPECT_EQ(update_mirror.findInstaller(version, kHostUpdatePackage, "linux", "x86_64", "deb"), "host.deb");
    EXPECT_TRUE(update_mirror.findInstaller(version, kHostUpdatePackage, "macosx", "arm64", "pkg").isEmpty());
    EXPECT_TRUE(update_mirror.findInstaller(version, kClientUpdatePackage, "windows", "x86_64", "msi").isEmpty());
    EXPECT_TRUE(update_mirror.findInstaller(version, kRouterUpdatePackage, "windows", "x86_64", "msi").isEmpty());
    EXPECT_TRUE(
        update_mirror.findInstaller(QVersionNumber(3, 6, 1), kHostUpdatePackage, "windows", "x86_64", "msi").isEmpty());
}
