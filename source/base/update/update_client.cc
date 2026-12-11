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

#include "base/update/update_client.h"

#include "base/build_config.h"
#include "base/serialization.h"
#include "base/version_constants.h"
#include "base/net/tcp_channel_proxy.h"
#include "base/peer/client_authenticator.h"
#include "base/threading/worker.h"
#include "base/update/update_platform.h"
#include "base/update/update_signatures.h"
#include "proto/key_exchange.h"
#include "proto/router.h"
#include "proto/router_constants.h"
#include "proto/router_update.h"

namespace {

const qint64 kMaxInstallerSize = 256 * 1024 * 1024;
const Minutes kReplyTimeout{ 5 };

} // namespace

//--------------------------------------------------------------------------------------------------
UpdateClient::UpdateClient(const QString& package, QObject* parent)
    : QObject(parent),
      package_(package)
{
    LOG(TRACE) << "Ctor";

    for (QByteArrayView public_key : kUpdatePublicKeys)
        public_keys_.append(public_key.toByteArray());
}

//--------------------------------------------------------------------------------------------------
UpdateClient::~UpdateClient()
{
    LOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::setPublicKeys(const QList<QByteArray>& public_keys)
{
    public_keys_ = public_keys;
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::setProxy(const ProxySettings& proxy)
{
    proxy_ = proxy;
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::start(const QString& address, quint16 port, const QByteArray& public_key,
                         const QVersionNumber& version, const QString& update_guid)
{
    CHECK(state_ == State::IDLE);

    os_ = UpdatePlatform::os();
    arch_ = UpdatePlatform::arch();
    format_ = UpdatePlatform::format();
    version_ = version;
    update_guid_ = update_guid;
    state_ = State::CHECKING;

    ClientAuthenticator* authenticator = new ClientAuthenticator();
    authenticator->setIdentify(proto::key_exchange::IDENTIFY_ANONYMOUS_V1);
    authenticator->setPeerPublicKey(public_key);
    authenticator->setSessionType(proto::router::SESSION_TYPE_UPDATE);

    tcp_channel_ = TcpChannelProxy::create(TcpChannel::Type::DIRECT, proxy_, authenticator, this);

    connect(tcp_channel_, &TcpChannel::sig_authenticated, this, &UpdateClient::onTcpReady);
    connect(tcp_channel_, &TcpChannel::sig_errorOccurred, this, &UpdateClient::onTcpErrorOccurred);
    connect(tcp_channel_, &TcpChannel::sig_messageReceived, this, &UpdateClient::onTcpMessageReceived);
    connect(Worker::current(), &Worker::sig_tick, this, &UpdateClient::onTimer);

    LOG(INFO) << "Connecting to the update server" << address << "port" << port << "for version" << version;
    tcp_channel_->connectTo(address, port);
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::download(const QString& file_path)
{
    CHECK(state_ == State::CHECKED);

    file_.setFileName(file_path);
    if (!file_.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        LOG(ERROR) << "Unable to open file" << file_path << ":" << file_.errorString();
        fail();
        return;
    }

    state_ = State::DOWNLOADING;
    requestFilePart();
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::onTcpReady()
{
    LOG(INFO) << "Connected to the update server of version" << tcp_channel_->peerVersion();
    tcp_channel_->setPaused(false);

    proto::router::PeerToUpdateServer message;
    proto::router::UpdateManifestRequest* request = message.mutable_update_manifest_request();
    request->set_request_id(++request_id_);
    request->set_version(version_.toString().toStdString());
    request->set_update_guid(update_guid_.toStdString());

    reply_deadline_ = Clock::now() + kReplyTimeout;
    tcp_channel_->send(0, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::onTcpErrorOccurred(TcpChannel::ErrorCode error_code)
{
    LOG(ERROR) << "Connection to the update server failed:" << error_code;
    fail();
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::onTcpMessageReceived(quint8 /* channel_id */, const QByteArray& buffer)
{
    reply_deadline_ = TimePoint::max();

    proto::router::UpdateServerToPeer message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Could not read message from the update server";
        fail();
        return;
    }

    if (message.has_update_manifest())
    {
        readManifest(message.update_manifest());
    }
    else if (message.has_update_file_part())
    {
        readFilePart(message.update_file_part());
    }
    else
    {
        LOG(ERROR) << "Unhandled message from the update server";
        fail();
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::onTimer(TimePoint now)
{
    if (now >= reply_deadline_)
    {
        LOG(ERROR) << "Update server does not reply";
        fail();
        return;
    }

    if (tcp_channel_)
        tcp_channel_->tick(now);
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::readManifest(const proto::router::UpdateManifest& manifest)
{
    if (state_ != State::CHECKING || manifest.request_id() != request_id_)
    {
        LOG(ERROR) << "Unexpected manifest from the update server";
        fail();
        return;
    }

    if (manifest.error_code() != proto::router::kErrorOk)
    {
        LOG(ERROR) << "Update server has no manifest of version" << version_ << ":" << manifest.error_code();
        fail();
        return;
    }

    const QByteArray data = QByteArray::fromStdString(manifest.manifest());

    std::optional<UpdateSignatures> signatures =
        UpdateSignatures::fromJson(QByteArray::fromStdString(manifest.signatures()));
    if (!signatures.has_value() || !signatures->verify(public_keys_, data))
    {
        LOG(ERROR) << "Manifest of version" << version_ << "is not signed by a key of ours";
        fail();
        return;
    }

    std::optional<UpdateInfo> update_info = UpdateInfo::fromManifest(data, QString(), package_, os_, arch_, format_);
    if (!update_info.has_value() || !update_info->isValid())
    {
        LOG(ERROR) << "Manifest of version" << version_ << "has no installer for" << package_ << os_ << arch_
                   << format_;
        fail();
        return;
    }

    if (update_info->version() != version_)
    {
        LOG(ERROR) << "Manifest of version" << version_ << "carries version" << update_info->version();
        fail();
        return;
    }

    if (update_info->version() <= kCurrentVersion)
    {
        LOG(ERROR) << "Version" << update_info->version() << "is not newer than version" << kCurrentVersion;
        fail();
        return;
    }

    // The server is asked for the very file the manifest names here.
    format_ = update_info->format();
    state_ = State::CHECKED;
    emit sig_checkFinished(*update_info);
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::readFilePart(const proto::router::UpdateFilePart& part)
{
    if (state_ != State::DOWNLOADING || part.request_id() != request_id_)
    {
        LOG(ERROR) << "Unexpected part of file from the update server";
        fail();
        return;
    }

    if (part.error_code() != proto::router::kErrorOk)
    {
        LOG(ERROR) << "Update server has no installer of version" << version_ << ":" << part.error_code();
        fail();
        return;
    }

    const qint64 offset = file_.pos();
    const qint64 data_size = static_cast<qint64>(part.data().size());

    if (part.offset() != offset || part.file_size() <= 0 || part.file_size() > kMaxInstallerSize ||
        (offset != 0 && part.file_size() != file_size_) || data_size == 0 || offset + data_size > part.file_size())
    {
        LOG(ERROR) << "Invalid part of file from the update server: offset" << part.offset() << "size"
                   << part.file_size() << "data" << data_size;
        fail();
        return;
    }

    file_size_ = part.file_size();

    if (file_.write(part.data().data(), data_size) != data_size)
    {
        LOG(ERROR) << "Unable to write file:" << file_.errorString();
        fail();
        return;
    }

    if (file_.pos() < file_size_)
    {
        requestFilePart();
        return;
    }

    file_.close();
    LOG(INFO) << "Installer of version" << version_ << "is downloaded (" << file_size_ << "bytes)";

    finish();
    emit sig_downloadCompleted();
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::requestFilePart()
{
    proto::router::PeerToUpdateServer message;
    proto::router::UpdateFileRequest* request = message.mutable_update_file_request();
    request->set_request_id(++request_id_);
    request->set_version(version_.toString().toStdString());
    request->set_package(package_.toStdString());
    request->set_os(os_.toStdString());
    request->set_arch(arch_.toStdString());
    request->set_format(format_.toStdString());
    request->set_offset(file_.pos());

    reply_deadline_ = Clock::now() + kReplyTimeout;
    tcp_channel_->send(0, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::fail()
{
    const State state = state_;
    finish();

    if (state == State::CHECKING)
        emit sig_checkFailed();
    else if (state == State::CHECKED || state == State::DOWNLOADING)
        emit sig_downloadFailed();
}

//--------------------------------------------------------------------------------------------------
void UpdateClient::finish()
{
    state_ = State::FINISHED;
    reply_deadline_ = TimePoint::max();
    file_.close();

    if (tcp_channel_)
    {
        tcp_channel_->disconnect(this);
        tcp_channel_.reset();
    }
}
