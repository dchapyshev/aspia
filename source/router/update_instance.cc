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

#include "base/serialization.h"
#include "base/threading/worker.h"
#include "proto/router_constants.h"
#include "proto/router_update.h"
#include "router/update_mirror.h"

namespace {

const qint64 kMaxFilePartSize = 256 * 1024;
const Minutes kIdleTimeout{ 2 };
const Minutes kSessionTimeout{ 30 };

} // namespace

//--------------------------------------------------------------------------------------------------
UpdateInstance::UpdateInstance(UpdateMirror& mirror, TcpChannel* channel, QObject* parent)
    : QObject(parent),
      mirror_(mirror),
      tcp_channel_(channel)
{
    LOG(TRACE) << "Ctor";

    CHECK(tcp_channel_);
    tcp_channel_->setParent(this);

    connect(tcp_channel_, &TcpChannel::sig_errorOccurred, this, &UpdateInstance::onTcpErrorOccurred);
    connect(tcp_channel_, &TcpChannel::sig_messageReceived, this, &UpdateInstance::onTcpMessageReceived);
    connect(Worker::current(), &Worker::sig_tick, this, &UpdateInstance::onTimer);
}

//--------------------------------------------------------------------------------------------------
UpdateInstance::~UpdateInstance()
{
    LOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void UpdateInstance::start()
{
    LOG(INFO) << "Update instance started for" << tcp_channel_->peerAddress() << "of version"
              << tcp_channel_->peerVersion();
    idle_deadline_ = Clock::now() + kIdleTimeout;
    session_deadline_ = Clock::now() + kSessionTimeout;
    tcp_channel_->setPaused(false);
}

//--------------------------------------------------------------------------------------------------
void UpdateInstance::sendManifest(const proto::router::UpdateManifestRequest& request)
{
    update_guid_ = QString::fromStdString(request.update_guid());

    proto::router::UpdateServerToPeer message;
    proto::router::UpdateManifest* manifest = message.mutable_update_manifest();
    manifest->set_request_id(request.request_id());
    manifest->set_version(request.version());

    const QVersionNumber version = UpdateMirror::versionFromName(QString::fromStdString(request.version()));
    if (version.isNull())
    {
        LOG(ERROR) << "Invalid version in manifest request:" << request.version();
        manifest->set_error_code(proto::router::kErrorInvalidRequest);
    }
    else
    {
        QByteArray manifest_data;
        QByteArray signatures;

        if (mirror_.readManifest(version, &manifest_data, &signatures))
        {
            LOG(INFO) << "Sending manifest of version" << version;
            manifest->set_error_code(proto::router::kErrorOk);
            manifest->set_manifest(manifest_data.toStdString());
            manifest->set_signatures(signatures.toStdString());
        }
        else
        {
            LOG(ERROR) << "No manifest of version" << version << "to send";
            manifest->set_error_code(proto::router::kErrorNotFound);
        }
    }

    refused_ = manifest->error_code() != proto::router::kErrorOk;
    tcp_channel_->send(0, serialize(message));
}

//--------------------------------------------------------------------------------------------------
const std::string& UpdateInstance::peerAddress() const
{
    return tcp_channel_->peerAddress();
}

//--------------------------------------------------------------------------------------------------
void UpdateInstance::onTcpErrorOccurred(TcpChannel::ErrorCode error_code)
{
    LOG(INFO) << "Network error:" << error_code;
    emit sig_finished();
}

//--------------------------------------------------------------------------------------------------
void UpdateInstance::onTcpMessageReceived(quint8 /* channel_id */, const QByteArray& buffer)
{
    if (refused_)
    {
        LOG(ERROR) << "Peer goes on after its request was refused";
        emit sig_finished();
        return;
    }

    // A peer asks for the next reply only once it has the previous one, so replies piling up mean a peer
    // that does not read them.
    static constexpr qint64 kMaxPendingBytes = 4 * 1024 * 1024;

    if (tcp_channel_->pendingBytes() > kMaxPendingBytes)
    {
        LOG(ERROR) << "Peer sends requests without reading the replies";
        emit sig_finished();
        return;
    }

    // A request names a version and a platform, nothing in it takes more.
    static constexpr qsizetype kMaxRequestSize = 1024;

    if (buffer.size() > kMaxRequestSize)
    {
        LOG(ERROR) << "Too large request from peer:" << buffer.size();
        emit sig_finished();
        return;
    }

    idle_deadline_ = Clock::now() + kIdleTimeout;

    proto::router::PeerToUpdateServer message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Could not read message from peer";
        emit sig_finished();
        return;
    }

    if (message.has_update_manifest_request())
    {
        emit sig_manifestRequest(message.update_manifest_request());
    }
    else if (message.has_update_file_request())
    {
        readFileRequest(message.update_file_request());
    }
    else
    {
        LOG(ERROR) << "Unhandled message from peer";
        emit sig_finished();
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateInstance::onTimer(TimePoint now)
{
    if (now >= session_deadline_)
    {
        LOG(INFO) << "Peer takes its update for too long";
        session_deadline_ = TimePoint::max();
        idle_deadline_ = TimePoint::max();
        emit sig_finished();
        return;
    }

    // A reply that is still being sent is not idleness of the peer. The keep-alive sends its ping after
    // the check, so the ping of the previous tick is out by now.
    if (now >= idle_deadline_ && tcp_channel_->pendingBytes() == 0)
    {
        LOG(INFO) << "Peer sends no requests";
        idle_deadline_ = TimePoint::max();
        emit sig_finished();
        return;
    }

    tcp_channel_->tick(now);
}

//--------------------------------------------------------------------------------------------------
void UpdateInstance::readFileRequest(const proto::router::UpdateFileRequest& request)
{
    if (update_guid_.isEmpty())
    {
        LOG(ERROR) << "File is requested before the manifest is sent";
        emit sig_finished();
        return;
    }

    proto::router::UpdateServerToPeer message;
    proto::router::UpdateFilePart* part = message.mutable_update_file_part();
    part->set_request_id(request.request_id());
    part->set_offset(request.offset());

    const QVersionNumber version = UpdateMirror::versionFromName(QString::fromStdString(request.version()));

    if (version.isNull() || request.package().empty() || request.os().empty() || request.arch().empty() ||
        request.format().empty() || request.offset() < 0)
    {
        LOG(ERROR) << "Invalid file request:" << request.version() << request.package() << request.os()
                   << request.arch() << request.format() << request.offset();
        part->set_error_code(proto::router::kErrorInvalidRequest);
    }
    else
    {
        const QString name = mirror_.findInstaller(version, QString::fromStdString(request.package()),
            QString::fromStdString(request.os()), QString::fromStdString(request.arch()),
            QString::fromStdString(request.format()));

        QByteArray data;
        qint64 file_size = 0;

        if (name.isEmpty())
        {
            part->set_error_code(proto::router::kErrorNotFound);
        }
        else if (mirror_.readInstaller(version, name, request.offset(), kMaxFilePartSize, &data, &file_size))
        {
            part->set_error_code(proto::router::kErrorOk);
            part->set_file_size(file_size);
            part->set_data(data.toStdString());

            if (file_size > 0)
                emit sig_downloadProgress(static_cast<int>((request.offset() + data.size()) * 100 / file_size));
        }
        else
        {
            LOG(ERROR) << "No part of file" << name << "of version" << version << "at offset" << request.offset();
            part->set_error_code(proto::router::kErrorNotFound);
        }
    }

    refused_ = part->error_code() != proto::router::kErrorOk;
    tcp_channel_->send(0, serialize(message));
}
