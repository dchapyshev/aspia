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

#include "router/update_instance.h"

#include <optional>

#include "base/build_config.h"
#include "base/serialization.h"
#include "base/version_constants.h"
#include "base/crypto/generic_hash.h"
#include "base/update/update_client.h"
#include "base/update/update_platform.h"
#include "base/update/update_signatures.h"
#include "proto/router_update.h"
#include "router/loopback_channel.h"
#include "router/router_test_base.h"
#include "router/router_test_worker.h"
#include "router/update_mirror.h"

namespace {

const qint64 kFilePartSize = 256 * 1024;

// The wait exists to fail a broken test instead of hanging forever, not to measure anything.
const Seconds kWaitTimeout{ 30 };

// A release that is ready in the mirror of every test.
const char kReadyVersion[] = "1.0.0";

const char kUpdateGuid[] = "2f6c0b1e-5d0a-4a55-9a0c-7f1f0d3c8e21";

//--------------------------------------------------------------------------------------------------
// The seed of ML-DSA-87 and test vector 1 of RFC 8032, section 7.1.
SecureByteArray privateKey()
{
    return SecureByteArray(QByteArray::fromHex(
        "b7744534d2d6c61b0e7456992fdf09b80233342da5726a4257bbf15b9ac061e9"
        "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"));
}

//--------------------------------------------------------------------------------------------------
QByteArray manifestJson(const QString& version, const QByteArray& msi)
{
    return QString(R"({
        "format": 1,
        "version": "%1",
        "path": "https://aspia.org/download",
        "packages": {
            "host": {
                "windows": { "x86_64": [ { "format": "msi", "file": "host.msi", "sha256": "%2" } ] }
            }
        }
    })").arg(version, QString::fromLatin1(GenericHash::hash(GenericHash::SHA256, msi).toHex())).toUtf8();
}

//--------------------------------------------------------------------------------------------------
// The manifest with the host installer |file| for the platform this test runs on.
QByteArray platformManifestJson(const QString& version, const QString& file, const QByteArray& data)
{
    return QString(R"({
        "format": 1,
        "version": "%1",
        "path": "https://aspia.org/download",
        "packages": {
            "host": {
                "%2": { "%3": [ { "format": "%4", "file": "%5", "sha256": "%6" } ] }
            }
        }
    })").arg(version, UpdatePlatform::os(), UpdatePlatform::arch(), UpdatePlatform::format(), file,
             QString::fromLatin1(GenericHash::hash(GenericHash::SHA256, data).toHex())).toUtf8();
}

//--------------------------------------------------------------------------------------------------
// A free loopback port. It is released before the server binds it, and the window between the two
// is harmless.
quint16 freePort()
{
    asio::io_context io_context;
    asio::ip::tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), 0);

    std::error_code error_code;
    asio::ip::tcp::acceptor acceptor(io_context);
    acceptor.open(endpoint.protocol(), error_code);
    CHECK(!error_code);
    acceptor.bind(endpoint, error_code);
    CHECK(!error_code);

    return acceptor.local_endpoint().port();
}

//--------------------------------------------------------------------------------------------------
QByteArray manifestRequest(qint64 request_id, const std::string& version)
{
    proto::router::PeerToUpdateServer message;
    proto::router::UpdateManifestRequest* request = message.mutable_update_manifest_request();
    request->set_request_id(request_id);
    request->set_version(version);
    request->set_update_guid(kUpdateGuid);
    return serialize(message);
}

//--------------------------------------------------------------------------------------------------
QByteArray fileRequest(qint64 request_id, const std::string& version, const std::string& package, const std::string& os,
                       qint64 offset)
{
    proto::router::PeerToUpdateServer message;
    proto::router::UpdateFileRequest* request = message.mutable_update_file_request();
    request->set_request_id(request_id);
    request->set_version(version);
    request->set_package(package);
    request->set_os(os);
    request->set_arch("x86_64");
    request->set_format("msi");
    request->set_offset(offset);
    return serialize(message);
}

//--------------------------------------------------------------------------------------------------
// The update client takes only a version newer than the application.
QVersionNumber versionAfterCurrent()
{
    return QVersionNumber(
        kCurrentVersion.majorVersion(), kCurrentVersion.minorVersion(), kCurrentVersion.microVersion() + 1);
}

//--------------------------------------------------------------------------------------------------
QByteArray manifestReply(qint64 request_id, const QString& version, const QByteArray& manifest)
{
    UpdateSignatures signatures;
    CHECK(signatures.sign(privateKey(), manifest));

    proto::router::UpdateServerToPeer message;
    proto::router::UpdateManifest* reply = message.mutable_update_manifest();
    reply->set_request_id(request_id);
    reply->set_error_code(proto::router::kErrorOk);
    reply->set_version(version.toStdString());
    reply->set_manifest(manifest.toStdString());
    reply->set_signatures(signatures.toJson().toStdString());
    return serialize(message);
}

//--------------------------------------------------------------------------------------------------
QByteArray partReply(qint64 request_id, qint64 offset, qint64 file_size, const QByteArray& data)
{
    proto::router::UpdateServerToPeer message;
    proto::router::UpdateFilePart* reply = message.mutable_update_file_part();
    reply->set_request_id(request_id);
    reply->set_error_code(proto::router::kErrorOk);
    reply->set_offset(offset);
    reply->set_file_size(file_size);
    reply->set_data(data.toStdString());
    return serialize(message);
}

} // namespace

class UpdateInstanceTest : public RouterTestBase
{
protected:
    void SetUp() override
    {
        RouterTestBase::SetUp();

        mirror_directory_ = temp_dir_.path() + "/updates";
        msi_ = QByteArray(kFilePartSize + kFilePartSize / 2, 'x');

        writeSigned(QString("versions/") + kReadyVersion + ".json", manifestJson(kReadyVersion, msi_));
        writeFile(QString("files/") + kReadyVersion + "/host.msi", msi_);

        std::unique_ptr<RouterTestWorker> worker = std::make_unique<RouterTestWorker>(file_path_);
        worker_ = worker.get();

        workers_.add(std::move(worker));
        workers_.start();
    }

    void writeFile(const QString& path, const QByteArray& data)
    {
        const QString file_path = mirror_directory_ + '/' + path;
        ASSERT_TRUE(QDir().mkpath(QFileInfo(file_path).absolutePath()));

        QFile file(file_path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(data), data.size());
    }

    void writeSigned(const QString& path, const QByteArray& data)
    {
        writeFile(path, data);

        UpdateSignatures signatures;
        ASSERT_TRUE(signatures.sign(privateKey(), data));
        writeFile(path + ".signatures", signatures.toJson());
    }

    QByteArray readFile(const QString& path) const
    {
        QFile file(mirror_directory_ + '/' + path);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    }

    // Lets the peer of |instance| take any update it asks for.
    static void allowUpdate(UpdateInstance* instance)
    {
        QObject::connect(instance, &UpdateInstance::sig_manifestRequest, instance, &UpdateInstance::sendManifest);
    }

    // The reply to the last one of |requests|.
    std::optional<proto::router::UpdateServerToPeer> replyToLast(const QList<QByteArray>& requests)
    {
        std::optional<proto::router::UpdateServerToPeer> result;

        worker_->invoke([&]()
        {
            UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);
            mirror.findReadyReleases();

            LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
            ASSERT_NE(channel.routerEnd(), nullptr);

            UpdateInstance instance(mirror, channel.routerEnd(), nullptr);
            allowUpdate(&instance);
            instance.start();

            for (const QByteArray& request : requests)
            {
                channel.clearSent();
                channel.receive(0, request);
            }
            ASSERT_FALSE(channel.sent().isEmpty());

            proto::router::UpdateServerToPeer message;
            ASSERT_TRUE(parse(channel.sent().back().buffer, &message));
            result = message;
        });

        return result;
    }

    std::optional<proto::router::UpdateServerToPeer> replyTo(const QByteArray& request)
    {
        return replyToLast({ request });
    }

    // The reply to a request for a file, which the peer makes after it has got the manifest.
    std::optional<proto::router::UpdateServerToPeer> replyToFileRequest(const QByteArray& request)
    {
        return replyToLast({ manifestRequest(1, kReadyVersion), request });
    }

    // What came of taking the update of |version| from the update server on the loopback interface,
    // with the manifest checked against |public_keys|.
    struct TakenUpdate
    {
        bool checked = false;
        bool downloaded = false;
        bool failed = false;
        UpdateInfo update_info;
        QByteArray file;
    };

    TakenUpdate takeUpdate(const QString& version, const QList<QByteArray>& public_keys)
    {
        TakenUpdate result;

        worker_->invoke([&]()
        {
            UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);
            mirror.findReadyReleases();

            const MlkemKeyPair key_pair = MlkemKeyPair::create();
            ASSERT_TRUE(key_pair.isValid());

            TcpServer server;
            server.setMlkemSeed(key_pair.seed());
            server.setAnonymousAccess(
                ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_UPDATE);

            QObject::connect(&server, &TcpServer::sig_newConnection, &server, [&]()
            {
                while (server.hasReadyConnections())
                {
                    UpdateInstance* instance = new UpdateInstance(mirror, server.nextReadyConnection(), &server);
                    allowUpdate(instance);
                    instance->start();
                }
            });

            const quint16 port = freePort();
            ASSERT_TRUE(server.start(port, "127.0.0.1"));

            takeFrom(port, key_pair.publicKey(), version, public_keys, &result);
        });

        return result;
    }

    using Reply = std::function<QByteArray(const proto::router::PeerToUpdateServer& request)>;

    // What came of taking the update of |version| from a server that answers every request with what
    // |reply| makes of it.
    TakenUpdate takeFromServer(const QString& version, const Reply& reply)
    {
        TakenUpdate result;

        worker_->invoke([&]()
        {
            const MlkemKeyPair key_pair = MlkemKeyPair::create();
            ASSERT_TRUE(key_pair.isValid());

            TcpServer server;
            server.setMlkemSeed(key_pair.seed());
            server.setAnonymousAccess(
                ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_UPDATE);

            ScopedQPointer<TcpChannel> server_end;
            QObject::connect(&server, &TcpServer::sig_newConnection, &server, [&]()
            {
                server_end.reset(server.nextReadyConnection());
                QObject::connect(server_end.get(), &TcpChannel::sig_messageReceived, &server,
                                 [&](quint8 /* channel_id */, const QByteArray& buffer)
                {
                    proto::router::PeerToUpdateServer request;
                    ASSERT_TRUE(parse(buffer, &request));
                    server_end->send(0, reply(request));
                });
                server_end->setPaused(false);
            });

            const quint16 port = freePort();
            ASSERT_TRUE(server.start(port, "127.0.0.1"));

            takeFrom(port, key_pair.publicKey(), version, { UpdateSignatures::publicKey(privateKey()) }, &result);
        });

        return result;
    }

    // Takes the update of |version| from the update server at |port| with the manifest checked against
    // |public_keys|. Called in the worker thread.
    void takeFrom(quint16 port, const QByteArray& server_key, const QString& version,
                  const QList<QByteArray>& public_keys, TakenUpdate* result)
    {
        const QString file_path = temp_dir_.path() + "/installer";

        UpdateClient client(kHostUpdatePackage);
        client.setPublicKeys(public_keys);

        QObject::connect(&client, &UpdateClient::sig_checkFinished, &client, [&](const UpdateInfo& update_info)
        {
            result->checked = true;
            result->update_info = update_info;
            client.download(file_path);
        });
        QObject::connect(&client, &UpdateClient::sig_checkFailed, &client, [&]() { result->failed = true; });
        QObject::connect(&client, &UpdateClient::sig_downloadCompleted, &client, [&]() { result->downloaded = true; });
        QObject::connect(&client, &UpdateClient::sig_downloadFailed, &client, [&]() { result->failed = true; });

        client.start("127.0.0.1", port, server_key, QVersionNumber::fromString(version), kUpdateGuid);

        const TimePoint deadline = Clock::now() + kWaitTimeout;
        while (!result->downloaded && !result->failed && Clock::now() < deadline)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);

        ASSERT_TRUE(result->downloaded || result->failed) << "Timed out taking the update";

        QFile file(file_path);
        if (file.open(QIODevice::ReadOnly))
            result->file = file.readAll();
    }

    QString mirror_directory_;
    QByteArray msi_;

    WorkerManager workers_;
    RouterTestWorker* worker_ = nullptr;
};

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateInstanceTest, ManifestOfReadyReleaseIsSent)
{
    writeSigned("stable.json", R"({ "format": 1, "targets": {}, "updates": [] })");
    writeSigned("versions/3.8.0.json", manifestJson("3.8.0", msi_));
    writeFile("files/3.8.0/host.msi", msi_);

    std::optional<proto::router::UpdateServerToPeer> message = replyTo(manifestRequest(7, "3.8.0"));
    ASSERT_TRUE(message.has_value());
    ASSERT_TRUE(message->has_update_manifest());

    const proto::router::UpdateManifest& manifest = message->update_manifest();
    EXPECT_EQ(manifest.request_id(), 7);
    EXPECT_EQ(manifest.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(manifest.version(), "3.8.0");
    EXPECT_EQ(QByteArray::fromStdString(manifest.manifest()), readFile("versions/3.8.0.json"));
    EXPECT_EQ(QByteArray::fromStdString(manifest.signatures()), readFile("versions/3.8.0.json.signatures"));
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateInstanceTest, ManifestOfMissingOrIncompleteReleaseIsNotFound)
{
    writeSigned("versions/3.8.0.json", manifestJson("3.8.0", msi_));

    std::optional<proto::router::UpdateServerToPeer> message = replyTo(manifestRequest(1, "3.8.0"));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_manifest().request_id(), 1);
    EXPECT_EQ(message->update_manifest().error_code(), proto::router::kErrorNotFound);

    message = replyTo(manifestRequest(2, "3.9.0"));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_manifest().error_code(), proto::router::kErrorNotFound);

    message = replyTo(manifestRequest(3, "latest"));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_manifest().request_id(), 3);
    EXPECT_EQ(message->update_manifest().error_code(), proto::router::kErrorInvalidRequest);
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateInstanceTest, InstallerIsSentInParts)
{
    writeSigned("versions/3.8.0.json", manifestJson("3.8.0", msi_));
    writeFile("files/3.8.0/host.msi", msi_);

    QByteArray received;
    qint64 request_id = 0;

    while (received.size() < msi_.size())
    {
        ++request_id;

        std::optional<proto::router::UpdateServerToPeer> message =
            replyToFileRequest(fileRequest(request_id, "3.8.0", "host", "windows", received.size()));
        ASSERT_TRUE(message.has_value());
        ASSERT_TRUE(message->has_update_file_part());

        const proto::router::UpdateFilePart& part = message->update_file_part();
        EXPECT_EQ(part.request_id(), request_id);
        ASSERT_EQ(part.error_code(), proto::router::kErrorOk);
        EXPECT_EQ(part.offset(), received.size());
        EXPECT_EQ(part.file_size(), msi_.size());
        ASSERT_FALSE(part.data().empty());
        EXPECT_LE(static_cast<qint64>(part.data().size()), kFilePartSize);

        received.append(QByteArray::fromStdString(part.data()));
    }

    EXPECT_EQ(received, msi_);

    std::optional<proto::router::UpdateServerToPeer> message =
        replyToFileRequest(fileRequest(9, "3.8.0", "host", "windows", msi_.size()));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorOk);
    EXPECT_TRUE(message->update_file_part().data().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateInstanceTest, ManifestRequestTellsGuidOfUpdate)
{
    writeSigned("versions/3.8.0.json", manifestJson("3.8.0", msi_));
    writeFile("files/3.8.0/host.msi", msi_);

    worker_->invoke([&]()
    {
        UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);
        mirror.findReadyReleases();

        LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
        ASSERT_NE(channel.routerEnd(), nullptr);

        UpdateInstance instance(mirror, channel.routerEnd(), nullptr);
        allowUpdate(&instance);
        instance.start();
        EXPECT_TRUE(instance.updateGuid().isEmpty());

        channel.receive(0, manifestRequest(1, "3.8.0"));
        EXPECT_EQ(instance.updateGuid(), kUpdateGuid);
    });
}

//--------------------------------------------------------------------------------------------------
// The installer takes two parts, the second one is half as long as the first.
TEST_F(UpdateInstanceTest, ProgressFollowsSentParts)
{
    worker_->invoke([&]()
    {
        UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);
        mirror.findReadyReleases();

        LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
        ASSERT_NE(channel.routerEnd(), nullptr);

        UpdateInstance instance(mirror, channel.routerEnd(), nullptr);
        allowUpdate(&instance);

        QList<int> progress;
        QObject::connect(&instance, &UpdateInstance::sig_downloadProgress, &instance,
                         [&](int percentage) { progress.append(percentage); });
        instance.start();

        channel.receive(0, manifestRequest(1, kReadyVersion));
        EXPECT_TRUE(progress.isEmpty());

        channel.receive(0, fileRequest(2, kReadyVersion, "host", "windows", 0));
        EXPECT_EQ(progress, (QList<int>{ 66 }));

        channel.receive(0, fileRequest(3, kReadyVersion, "host", "windows", kFilePartSize));
        EXPECT_EQ(progress, (QList<int>{ 66, 100 }));
    });
}

//--------------------------------------------------------------------------------------------------
// Nothing is sent to a peer whose update is not allowed, and it can not get the file without the manifest.
TEST_F(UpdateInstanceTest, FileIsNotSentBeforeManifest)
{
    worker_->invoke([&]()
    {
        UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);
        mirror.findReadyReleases();

        LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
        ASSERT_NE(channel.routerEnd(), nullptr);

        UpdateInstance instance(mirror, channel.routerEnd(), nullptr);

        bool dropped = false;
        QObject::connect(&instance, &UpdateInstance::sig_finished, &instance, [&]() { dropped = true; });
        instance.start();

        channel.receive(0, manifestRequest(1, kReadyVersion));
        EXPECT_FALSE(dropped);
        EXPECT_TRUE(channel.sent().isEmpty());

        channel.receive(0, fileRequest(2, kReadyVersion, "host", "windows", 0));
        EXPECT_TRUE(dropped);
        EXPECT_TRUE(channel.sent().isEmpty());
    });
}

//--------------------------------------------------------------------------------------------------
TEST_F(UpdateInstanceTest, OnlyInstallersOfReadyReleaseAreSent)
{
    writeSigned("versions/3.8.0.json", manifestJson("3.8.0", msi_));
    writeFile("files/3.8.0/host.msi", msi_);

    std::optional<proto::router::UpdateServerToPeer> message = replyToFileRequest(fileRequest(1, "3.8.0", "client", "windows", 0));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorNotFound);

    message = replyToFileRequest(fileRequest(2, "3.8.0", "host", "linux", 0));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorNotFound);

    message = replyToFileRequest(fileRequest(3, "3.9.0", "host", "windows", 0));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorNotFound);

    message = replyToFileRequest(fileRequest(4, "3.8.0", "host", "windows", msi_.size() + 1));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorNotFound);

    message = replyToFileRequest(fileRequest(5, "3.8.0", "host", "windows", -1));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().request_id(), 5);
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorInvalidRequest);

    message = replyToFileRequest(fileRequest(6, "3.8.0", "", "windows", 0));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorInvalidRequest);
}

//--------------------------------------------------------------------------------------------------
// A release is handed out whole: while one installer of it is missing, the one in place is not sent.
TEST_F(UpdateInstanceTest, InstallerOfIncompleteReleaseIsNotSent)
{
    const QByteArray manifest = QString(R"({
        "format": 1,
        "version": "3.8.0",
        "path": "https://aspia.org/download",
        "packages": {
            "host": {
                "windows": { "x86_64": [ { "format": "msi", "file": "host.msi", "sha256": "%1" } ] },
                "linux": { "x86_64": [ { "format": "deb", "file": "host.deb", "sha256": "%1" } ] }
            }
        }
    })").arg(QString::fromLatin1(GenericHash::hash(GenericHash::SHA256, msi_).toHex())).toUtf8();

    writeSigned("versions/3.8.0.json", manifest);
    writeFile("files/3.8.0/host.msi", msi_);

    std::optional<proto::router::UpdateServerToPeer> message = replyToFileRequest(fileRequest(1, "3.8.0", "host", "windows", 0));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorNotFound);

    writeFile("files/3.8.0/host.deb", msi_);

    message = replyToFileRequest(fileRequest(2, "3.8.0", "host", "windows", 0));
    ASSERT_TRUE(message.has_value());
    EXPECT_EQ(message->update_file_part().error_code(), proto::router::kErrorOk);
}

//--------------------------------------------------------------------------------------------------
// A peer that asks for parts of the file without reading them is dropped before the replies take up
// the memory of the router.
TEST_F(UpdateInstanceTest, PeerThatDoesNotReadIsDropped)
{
    writeSigned("versions/3.8.0.json", manifestJson("3.8.0", msi_));
    writeFile("files/3.8.0/host.msi", msi_);

    bool dropped = false;

    worker_->invoke([&]()
    {
        UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);
        mirror.findReadyReleases();

        const MlkemKeyPair key_pair = MlkemKeyPair::create();
        ASSERT_TRUE(key_pair.isValid());

        TcpServer server;
        server.setMlkemSeed(key_pair.seed());
        server.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_UPDATE);

        QObject::connect(&server, &TcpServer::sig_newConnection, &server, [&]()
        {
            while (server.hasReadyConnections())
            {
                UpdateInstance* instance = new UpdateInstance(mirror, server.nextReadyConnection(), &server);
                allowUpdate(instance);
                QObject::connect(instance, &UpdateInstance::sig_finished, &server, [&]() { dropped = true; });
                instance->start();
            }
        });

        const quint16 port = freePort();
        ASSERT_TRUE(server.start(port, "127.0.0.1"));

        ClientAuthenticator* authenticator = new ClientAuthenticator();
        authenticator->setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
        authenticator->setPeerPublicKey(key_pair.publicKey());
        authenticator->setSessionType(proto::router::SESSION_TYPE_UPDATE);

        // The channel stays paused after the handshake, so the peer never reads the replies.
        TcpChannelNative peer(TcpChannel::Type::DIRECT, authenticator);
        QObject::connect(&peer, &TcpChannel::sig_authenticated, &peer, [&]()
        {
            peer.send(0, manifestRequest(1, "3.8.0"));

            for (qint64 request_id = 2; request_id <= 101; ++request_id)
                peer.send(0, fileRequest(request_id, "3.8.0", "host", "windows", 0));
        });

        peer.connectTo("127.0.0.1", port, kWaitTimeout);

        const TimePoint deadline = Clock::now() + kWaitTimeout;
        while (!dropped && Clock::now() < deadline)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
    });

    EXPECT_TRUE(dropped);
}

//--------------------------------------------------------------------------------------------------
// A peer that sends no requests gives its place on the server up.
TEST_F(UpdateInstanceTest, SilentPeerIsDropped)
{
    worker_->invoke([&]()
    {
        UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);

        LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
        ASSERT_NE(channel.routerEnd(), nullptr);

        UpdateInstance instance(mirror, channel.routerEnd(), nullptr);

        bool dropped = false;
        QObject::connect(&instance, &UpdateInstance::sig_finished, &instance, [&]() { dropped = true; });
        instance.start();

        emit Worker::current()->sig_tick(Clock::now() + Minutes(1));
        EXPECT_FALSE(dropped);

        // The keep-alive of the tick goes out and comes back.
        channel.settle();

        emit Worker::current()->sig_tick(Clock::now() + Minutes(3));
        EXPECT_TRUE(dropped);
    });
}

//--------------------------------------------------------------------------------------------------
// A host is given half an hour to update. A peer that asks for parts of the file and stops reading them
// is not idle while the replies wait to be sent, and gives its place up when that time is out.
TEST_F(UpdateInstanceTest, PeerThatStopsReadingIsDroppedWhenItsTimeIsOut)
{
    writeSigned("versions/3.8.0.json", manifestJson("3.8.0", msi_));
    writeFile("files/3.8.0/host.msi", msi_);

    worker_->invoke([&]()
    {
        UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);
        mirror.findReadyReleases();

        const MlkemKeyPair key_pair = MlkemKeyPair::create();
        ASSERT_TRUE(key_pair.isValid());

        TcpServer server;
        server.setMlkemSeed(key_pair.seed());
        server.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_UPDATE);

        TcpChannel* router_end = nullptr;
        bool dropped = false;

        QObject::connect(&server, &TcpServer::sig_newConnection, &server, [&]()
        {
            while (server.hasReadyConnections())
            {
                router_end = server.nextReadyConnection();

                UpdateInstance* instance = new UpdateInstance(mirror, router_end, &server);
                allowUpdate(instance);
                QObject::connect(instance, &UpdateInstance::sig_finished, &server, [&]() { dropped = true; });
                instance->start();
            }
        });

        const quint16 port = freePort();
        ASSERT_TRUE(server.start(port, "127.0.0.1"));

        ClientAuthenticator* authenticator = new ClientAuthenticator();
        authenticator->setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
        authenticator->setPeerPublicKey(key_pair.publicKey());
        authenticator->setSessionType(proto::router::SESSION_TYPE_UPDATE);

        bool authenticated = false;

        // The channel stays paused after the handshake, so the peer never reads the replies.
        TcpChannelNative peer(TcpChannel::Type::DIRECT, authenticator);
        QObject::connect(&peer, &TcpChannel::sig_authenticated, &peer, [&]()
        {
            authenticated = true;
            peer.send(0, manifestRequest(1, "3.8.0"));
        });

        peer.connectTo("127.0.0.1", port, kWaitTimeout);

        qint64 request_id = 1;

        // The socket buffers of the system take in an unknown number of replies, up to 10 MB on Linux. The
        // parts are asked for one by one until the replies pile up, and never as many as the server refuses.
        const TimePoint deadline = Clock::now() + kWaitTimeout;
        while ((!router_end || router_end->pendingBytes() < 4 * kFilePartSize) && !dropped && Clock::now() < deadline)
        {
            if (authenticated && router_end && peer.pendingBytes() == 0 && router_end->totalRx() == peer.totalTx())
                peer.send(0, fileRequest(++request_id, "3.8.0", "host", "windows", 0));

            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
        }

        ASSERT_FALSE(dropped);
        ASSERT_NE(router_end, nullptr);
        ASSERT_GE(router_end->pendingBytes(), 4 * kFilePartSize);

        emit Worker::current()->sig_tick(Clock::now() + Minutes(3));
        EXPECT_FALSE(dropped);

        emit Worker::current()->sig_tick(Clock::now() + Minutes(31));
        EXPECT_TRUE(dropped);
    });
}

//--------------------------------------------------------------------------------------------------
// The server is asked for a manifest or a part of a file and nothing else. A peer that sends anything
// else does not keep its place by it: neither bytes that are no message, nor a message with no request.
TEST_F(UpdateInstanceTest, MessageThatIsNotRequestDropsPeer)
{
    const QByteArray kMessages[] = { QByteArray::fromHex("ffffff"), QByteArray::fromHex("7801") };

    for (const QByteArray& message : kMessages)
    {
        worker_->invoke([&]()
        {
            UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);

            LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
            ASSERT_NE(channel.routerEnd(), nullptr);

            UpdateInstance instance(mirror, channel.routerEnd(), nullptr);

            bool dropped = false;
            QObject::connect(&instance, &UpdateInstance::sig_finished, &instance, [&]() { dropped = true; });
            instance.start();

            channel.receive(0, message);
            EXPECT_TRUE(dropped) << message.toHex().toStdString();
            EXPECT_TRUE(channel.sent().isEmpty());
        });
    }
}

//--------------------------------------------------------------------------------------------------
// A request names a version and a platform. A peer that sends more than they take is dropped, while a
// wrong request of a size that is in order is answered with an error.
TEST_F(UpdateInstanceTest, TooLargeRequestDropsPeer)
{
    const struct { size_t version_size; bool dropped; qsizetype replies; } kCases[] = { { 900, false, 1 }, { 2000, true, 0 } };

    for (const auto& test_case : kCases)
    {
        worker_->invoke([&]()
        {
            UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);

            LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
            ASSERT_NE(channel.routerEnd(), nullptr);

            UpdateInstance instance(mirror, channel.routerEnd(), nullptr);

            bool dropped = false;
            QObject::connect(&instance, &UpdateInstance::sig_finished, &instance, [&]() { dropped = true; });
            allowUpdate(&instance);
            instance.start();

            channel.receive(0, manifestRequest(1, std::string(test_case.version_size, '1')));
            EXPECT_EQ(dropped, test_case.dropped) << test_case.version_size;
            EXPECT_EQ(channel.sent().size(), test_case.replies) << test_case.version_size;
        });
    }
}

//--------------------------------------------------------------------------------------------------
// An application gives up when the server refuses its request. A peer that asks on after a refusal is
// told why once and is dropped then.
TEST_F(UpdateInstanceTest, PeerThatGoesOnAfterRefusalIsDropped)
{
    worker_->invoke([&]()
    {
        UpdateMirror mirror(mirror_directory_, QString(), { UpdateSignatures::publicKey(privateKey()) }, kStableUpdateChannel);

        LoopbackChannel channel(proto::router::SESSION_TYPE_UPDATE);
        ASSERT_NE(channel.routerEnd(), nullptr);

        UpdateInstance instance(mirror, channel.routerEnd(), nullptr);

        bool dropped = false;
        QObject::connect(&instance, &UpdateInstance::sig_finished, &instance, [&]() { dropped = true; });
        allowUpdate(&instance);
        instance.start();

        channel.receive(0, manifestRequest(1, "3.8.0"));
        EXPECT_FALSE(dropped);
        ASSERT_EQ(channel.sent().size(), 1);

        proto::router::UpdateServerToPeer reply;
        ASSERT_TRUE(parse(channel.sent().back().buffer, &reply));
        EXPECT_EQ(reply.update_manifest().error_code(), proto::router::kErrorNotFound);

        channel.receive(0, manifestRequest(2, "3.8.0"));
        EXPECT_TRUE(dropped);
        EXPECT_EQ(channel.sent().size(), 1);
    });
}

//--------------------------------------------------------------------------------------------------
// A client takes the signed manifest and the installer of its platform from the update server, in
// parts.
TEST_F(UpdateInstanceTest, ClientTakesUpdateFromServer)
{
    if (UpdatePlatform::format().isEmpty())
        GTEST_SKIP() << "No package format on this system";

    const QString version = versionAfterCurrent().toString();
    writeSigned("versions/" + version + ".json", platformManifestJson(version, "host.pkg", msi_));
    writeFile("files/" + version + "/host.pkg", msi_);

    const TakenUpdate update = takeUpdate(version, { UpdateSignatures::publicKey(privateKey()) });
    EXPECT_TRUE(update.checked);
    EXPECT_TRUE(update.downloaded);
    EXPECT_FALSE(update.failed);
    EXPECT_EQ(update.update_info.version(), versionAfterCurrent());
    EXPECT_EQ(update.file, msi_);
}

//--------------------------------------------------------------------------------------------------
// A manifest that is not signed by a key the client trusts is refused before any file is taken.
TEST_F(UpdateInstanceTest, ClientRefusesManifestOfAnotherKey)
{
    if (UpdatePlatform::format().isEmpty())
        GTEST_SKIP() << "No package format on this system";

    const QString version = versionAfterCurrent().toString();
    writeSigned("versions/" + version + ".json", platformManifestJson(version, "host.pkg", msi_));
    writeFile("files/" + version + "/host.pkg", msi_);

    // The manifest is taken with the key it is signed by, so nothing but the key stops the client below.
    ASSERT_TRUE(takeUpdate(version, { UpdateSignatures::publicKey(privateKey()) }).checked);
    ASSERT_TRUE(QFile::remove(temp_dir_.path() + "/installer"));

    const QByteArray other_key = UpdateSignatures::publicKey(SecureByteArray(QByteArray(64, '\x11')));

    const TakenUpdate update = takeUpdate(version, { other_key });
    EXPECT_FALSE(update.checked);
    EXPECT_TRUE(update.failed);
    EXPECT_TRUE(update.file.isEmpty());
}

//--------------------------------------------------------------------------------------------------
// A version that is not newer than the client is refused, whatever the server offers.
TEST_F(UpdateInstanceTest, ClientRefusesVersionNotNewerThanItself)
{
    if (UpdatePlatform::format().isEmpty())
        GTEST_SKIP() << "No package format on this system";

    writeSigned("versions/1.0.0.json", platformManifestJson("1.0.0", "host.pkg", msi_));
    writeFile("files/1.0.0/host.pkg", msi_);

    const TakenUpdate update = takeUpdate("1.0.0", { UpdateSignatures::publicKey(privateKey()) });
    EXPECT_FALSE(update.checked);
    EXPECT_TRUE(update.failed);
}

//--------------------------------------------------------------------------------------------------
// A manifest of another version than the one asked for is refused, signed as it is.
TEST_F(UpdateInstanceTest, ClientRefusesManifestOfAnotherVersion)
{
    if (UpdatePlatform::format().isEmpty())
        GTEST_SKIP() << "No package format on this system";

    const QString version = versionAfterCurrent().toString();
    const QVersionNumber other_version(versionAfterCurrent().majorVersion(), versionAfterCurrent().minorVersion(),
                                       versionAfterCurrent().microVersion() + 1);
    const QByteArray manifest = platformManifestJson(other_version.toString(), "host.pkg", msi_);

    const TakenUpdate update = takeFromServer(version, [&](const proto::router::PeerToUpdateServer& request)
    {
        return manifestReply(request.update_manifest_request().request_id(), version, manifest);
    });

    EXPECT_FALSE(update.checked);
    EXPECT_TRUE(update.failed);
}

//--------------------------------------------------------------------------------------------------
// The manifest of another version ends the update with the first request, the one that carries the guid.
TEST_F(UpdateInstanceTest, ClientReportsGuidOfUpdate)
{
    const QString version = versionAfterCurrent().toString();
    const QByteArray manifest = manifestJson("1.0.0", msi_);
    std::string update_guid;

    takeFromServer(version, [&](const proto::router::PeerToUpdateServer& request)
    {
        update_guid = request.update_manifest_request().update_guid();
        return manifestReply(request.update_manifest_request().request_id(), version, manifest);
    });

    EXPECT_EQ(update_guid, kUpdateGuid);
}

//--------------------------------------------------------------------------------------------------
// A part of the file that does not follow what was asked for stops the download on that very part.
TEST_F(UpdateInstanceTest, ClientRefusesBrokenParts)
{
    if (UpdatePlatform::format().isEmpty())
        GTEST_SKIP() << "No package format on this system";

    const QString version = versionAfterCurrent().toString();
    const QByteArray manifest = platformManifestJson(version, "host.pkg", msi_);
    const qint64 file_size = msi_.size();

    using PartReply = std::function<QByteArray(qint64 request_id, qint64 offset)>;

    // The file takes two parts. Without its check the client would go on past the broken part, so
    // the number of the parts it asked for tells which check stopped it.
    struct Case
    {
        const char* name;
        int parts_asked;
        bool is_valid;
        PartReply reply;
    };

    const QList<Case> cases =
    {
        { "valid parts", 2, true, [&](qint64 request_id, qint64 offset)
          { return partReply(request_id, offset, file_size, msi_.mid(offset, kFilePartSize)); } },
        { "reply to another request", 1, false, [&](qint64 request_id, qint64 offset)
          { return partReply(request_id + 1, offset, file_size, msi_.mid(offset, kFilePartSize)); } },
        { "another offset", 1, false, [&](qint64 request_id, qint64 offset)
          { return partReply(request_id, offset + 1, file_size, msi_.mid(offset, kFilePartSize)); } },
        { "size of the file changes", 2, false, [&](qint64 request_id, qint64 offset)
          { return partReply(request_id, offset, offset == 0 ? file_size - 1 : file_size,
                             msi_.mid(offset, kFilePartSize)); } },
        { "file too large", 1, false, [&](qint64 request_id, qint64 offset)
          { return partReply(request_id, offset, 256 * 1024 * 1024 + 1, msi_.mid(offset, kFilePartSize)); } },
        { "no data", 1, false, [&](qint64 request_id, qint64 offset)
          { return partReply(request_id, offset, file_size, QByteArray()); } },
        { "data past the end of the file", 1, false, [&](qint64 request_id, qint64 offset)
          { return partReply(request_id, offset, 10, msi_.mid(offset, kFilePartSize)); } },
    };

    for (const Case& test_case : cases)
    {
        SCOPED_TRACE(test_case.name);

        int parts_asked = 0;

        const TakenUpdate update = takeFromServer(version, [&](const proto::router::PeerToUpdateServer& request)
        {
            if (request.has_update_manifest_request())
                return manifestReply(request.update_manifest_request().request_id(), version, manifest);

            ++parts_asked;

            const proto::router::UpdateFileRequest& file_request = request.update_file_request();
            return test_case.reply(file_request.request_id(), file_request.offset());
        });

        EXPECT_TRUE(update.checked);
        EXPECT_EQ(update.downloaded, test_case.is_valid);
        EXPECT_EQ(update.failed, !test_case.is_valid);
        EXPECT_EQ(parts_asked, test_case.parts_asked);

        if (test_case.is_valid)
            EXPECT_EQ(update.file, msi_);
    }
}

//--------------------------------------------------------------------------------------------------
// A server that takes the request and does not reply fails the update instead of holding it forever.
TEST_F(UpdateInstanceTest, ClientGivesUpOnServerThatDoesNotReply)
{
    bool failed = false;

    worker_->invoke([&]()
    {
        const MlkemKeyPair key_pair = MlkemKeyPair::create();
        ASSERT_TRUE(key_pair.isValid());

        // The server takes the request and never replies to it, while its channel answers the keep-alive.
        TcpServer server;
        server.setMlkemSeed(key_pair.seed());
        server.setAnonymousAccess(ServerAuthenticator::AnonymousAccess::ENABLE, proto::router::SESSION_TYPE_UPDATE);

        ScopedQPointer<TcpChannel> server_end;
        bool request_received = false;

        QObject::connect(&server, &TcpServer::sig_newConnection, &server, [&]()
        {
            server_end.reset(server.nextReadyConnection());
            QObject::connect(server_end.get(), &TcpChannel::sig_messageReceived, &server,
                             [&]() { request_received = true; });
            server_end->setPaused(false);
        });

        const quint16 port = freePort();
        ASSERT_TRUE(server.start(port, "127.0.0.1"));

        UpdateClient client(kHostUpdatePackage);
        QObject::connect(&client, &UpdateClient::sig_checkFailed, &client, [&]() { failed = true; });
        client.start("127.0.0.1", port, key_pair.publicKey(), versionAfterCurrent(), kUpdateGuid);

        const TimePoint deadline = Clock::now() + kWaitTimeout;
        while (!request_received && !failed && Clock::now() < deadline)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
        ASSERT_TRUE(request_received) << "The request did not reach the server";

        // The keep-alive alone does not end the connection on this tick: it only sends its ping.
        emit Worker::current()->sig_tick(Clock::now() + Minutes(6));
    });

    EXPECT_TRUE(failed);
}
