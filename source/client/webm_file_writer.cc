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

#include "client/webm_file_writer.h"

#include <QDateTime>
#include <QDir>

#include <dav1d/dav1d.h>
#include <mkvmuxer/mkvmuxer.h>
#include <mkvmuxer/mkvwriter.h>

#include "base/logging.h"
#include "proto/desktop_audio.h"
#include "proto/desktop_video.h"

namespace {

//--------------------------------------------------------------------------------------------------
QString sanitizedFileName(const QString& name)
{
    static const QString kInvalidCharacters = "/\\:*?\"<>|";

    QString result = name;

    for (const QChar& character : kInvalidCharacters)
        result.replace(character, '_');

    return result;
}

//--------------------------------------------------------------------------------------------------
QByteArray av1CodecPrivate(std::string_view key_frame)
{
    static const int kMarkerAndVersion = 0x81;

    Dav1dSequenceHeader header;
    const int ret = dav1d_parse_sequence_header(
        &header, reinterpret_cast<const quint8*>(key_frame.data()), key_frame.size());
    if (ret != 0)
    {
        LOG(ERROR) << "dav1d_parse_sequence_header failed:" << ret;
        return QByteArray();
    }

    const auto& operating_point = header.operating_points[0];
    const int level = (operating_point.major_level - 2) * 4 + operating_point.minor_level;

    QByteArray result;
    result.append(static_cast<char>(kMarkerAndVersion));
    result.append(static_cast<char>((header.profile << 5) | level));
    result.append(static_cast<char>((operating_point.tier << 7) | ((header.hbd != 0) << 6) |
                                    ((header.hbd == 2) << 5) | (header.monochrome << 4) |
                                    (header.ss_hor << 3) | (header.ss_ver << 2) | header.chr));
    result.append('\0');
    return result;
}

} // namespace

//--------------------------------------------------------------------------------------------------
WebmFileWriter::WebmFileWriter(const QString& path, const QString& name)
    : path_(path),
      name_(sanitizedFileName(name)),
      last_video_encoding_(proto::video::ENCODING_UNKNOWN)
{
    LOG(INFO) << "Ctor (path=" << path << "name=" << name.data() << ")";
}

//--------------------------------------------------------------------------------------------------
WebmFileWriter::~WebmFileWriter()
{
    LOG(INFO) << "Dtor";
    close();
}

//--------------------------------------------------------------------------------------------------
void WebmFileWriter::addVideoPacket(const proto::video::Packet& packet, const QSize& frame_size)
{
    static const std::string_view kTemporalDelimiter("\x12\x00", 2);

    const bool is_key_frame =
        packet.has_format() || (packet.flags() & proto::video::PACKET_FLAG_IS_KEY_FRAME);

    if (packet.encoding() != last_video_encoding_ || frame_size != last_frame_size_)
    {
        close();

        if (!is_key_frame)
            return;

        const char* codec_id = nullptr;
        QByteArray codec_private;

        switch (packet.encoding())
        {
            case proto::video::ENCODING_VP8:
                codec_id = mkvmuxer::Tracks::kVp8CodecId;
                break;

            case proto::video::ENCODING_VP9:
                codec_id = mkvmuxer::Tracks::kVp9CodecId;
                break;

            case proto::video::ENCODING_AV1:
                codec_id = mkvmuxer::Tracks::kAv1CodecId;
                codec_private = av1CodecPrivate(packet.data());
                break;

            default:
                LOG(ERROR) << "Not supported video encoding:" << packet.encoding();
                return;
        }

        if (!init())
        {
            LOG(ERROR) << "init failed";
            return;
        }

        if (!addVideoTrack(frame_size.width(), frame_size.height(), codec_id, codec_private))
        {
            last_error_ = Error::WRITE_FILE;
            return;
        }

        if (!addAudioTrack(proto::audio::Packet::SAMPLING_RATE_48000,
                           proto::audio::Packet::CHANNELS_STEREO,
                           mkvmuxer::Tracks::kOpusCodecId))
        {
            last_error_ = Error::WRITE_FILE;
            return;
        }

        last_video_encoding_ = packet.encoding();
        last_frame_size_ = frame_size;
    }

    if (!segment_)
        return;

    DCHECK(video_track_num_);
    DCHECK(audio_track_num_);

    TimePoint current = Clock::now();
    NanoSeconds timestamp;

    if (video_start_time_.has_value())
    {
        timestamp = DurationCast<NanoSeconds>(current - *video_start_time_);
    }
    else
    {
        video_start_time_.emplace(current);
        timestamp = NanoSeconds(0);
    }

    std::string_view frame = packet.data();
    if (packet.encoding() == proto::video::ENCODING_AV1 && frame.starts_with(kTemporalDelimiter))
        frame.remove_prefix(kTemporalDelimiter.size());

    writeFrame(frame, timestamp, video_track_num_, is_key_frame);
}

//--------------------------------------------------------------------------------------------------
void WebmFileWriter::addAudioPacket(const proto::audio::Packet& packet)
{
    if (packet.encoding() != proto::audio::ENCODING_OPUS ||
        packet.channels() != proto::audio::Packet::CHANNELS_STEREO ||
        packet.sampling_rate() != proto::audio::Packet::SAMPLING_RATE_48000)
    {
        // Unsupported audio packet.
        return;
    }

    if (!segment_ || !audio_track_num_)
        return;

    for (int i = 0; i < packet.data_size(); ++i)
    {
        TimePoint current = Clock::now();
        NanoSeconds timestamp;

        if (video_start_time_.has_value())
        {
            timestamp = DurationCast<NanoSeconds>(current - *video_start_time_);
        }
        else
        {
            video_start_time_.emplace(current);
            timestamp = NanoSeconds(0);
        }

        writeFrame(packet.data(i), timestamp, audio_track_num_, false);
    }
}

//--------------------------------------------------------------------------------------------------
bool WebmFileWriter::init()
{
    QDir directory(path_);

    if (!directory.exists())
    {
        LOG(INFO) << "Path" << path_ << "not exists yet";

        if (directory.mkpath(path_))
        {
            LOG(INFO) << "Path created successfully";
        }
        else
        {
            LOG(ERROR) << "Unable to create path";
            last_error_ = Error::CREATE_DIRECTORY;
            return false;
        }
    }
    else
    {
        LOG(INFO) << "Path" << path_ << "already exists";
    }

    QString time = QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss.zzz");
    QString file_name = QString("/%1-%2.%3.webm").arg(name_, time).arg(file_counter_);
    QString file_path = path_ + file_name;

    LOG(INFO) << "New video file:" << file_path;

#if defined(Q_OS_WINDOWS)
    if (_wfopen_s(&file_, reinterpret_cast<const wchar_t*>(file_path.utf16()), L"wb") != 0)
#else
    file_ = fopen(file_path.toLocal8Bit().data(), "wb");
    if (!file_)
#endif
    {
        LOG(ERROR) << "Could not open file for writing";
        last_error_ = Error::CREATE_FILE;
        return false;
    }

    mkv_writer_ = std::make_unique<mkvmuxer::MkvWriter>(file_);
    segment_ = std::make_unique<mkvmuxer::Segment>();

    if (!segment_->Init(mkv_writer_.get()))
    {
        LOG(ERROR) << "Cannot init segment";
        last_error_ = Error::WRITE_FILE;
        close();
        return false;
    }

    segment_->set_mode(mkvmuxer::Segment::kFile);

    mkvmuxer::SegmentInfo* const segment_info = segment_->GetSegmentInfo();
    if (!segment_info)
    {
        LOG(ERROR) << "Segment has no SegmentInfo";
        last_error_ = Error::WRITE_FILE;
        close();
        return false;
    }

    segment_info->set_writing_app("Aspia");

    ++file_counter_;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool WebmFileWriter::addAudioTrack(int sample_rate, int channels, std::string_view codec_id)
{
    if (audio_track_num_ != 0)
    {
        LOG(ERROR) << "Cannot add audio track: it already exists";
        return false;
    }

    if (codec_id.empty())
    {
        LOG(ERROR) << "Cannot add audio track with empty codec id";
        return false;
    }

    audio_track_num_ = segment_->AddAudioTrack(sample_rate, channels, 0);
    if (!audio_track_num_)
    {
        LOG(ERROR) << "Cannot add audio track on segment";
        return false;
    }

    mkvmuxer::AudioTrack* const audio_track = static_cast<mkvmuxer::AudioTrack*>(
        segment_->GetTrackByNumber(audio_track_num_));
    if (!audio_track)
    {
        LOG(ERROR) << "Unable to set audio codec id: track look up failed";
        return false;
    }

    audio_track->set_codec_id(codec_id.data());
    return true;
}

//--------------------------------------------------------------------------------------------------
bool WebmFileWriter::addVideoTrack(int width, int height, std::string_view codec_id,
                                   const QByteArray& codec_private)
{
    if (video_track_num_ != 0)
    {
        LOG(ERROR) << "Cannot add video track: it already exists";
        return false;
    }

    if (codec_id.empty())
    {
        LOG(ERROR) << "Cannot add video track with empty codec id";
        return false;
    }

    video_track_num_ = segment_->AddVideoTrack(width, height, 0);
    if (!video_track_num_)
    {
        LOG(ERROR) << "Cannot add video track on segment";
        return false;
    }

    mkvmuxer::VideoTrack* const video_track = static_cast<mkvmuxer::VideoTrack*>(
        segment_->GetTrackByNumber(video_track_num_));
    if (!video_track)
    {
        LOG(ERROR) << "Unable to set video codec id: track look up failed";
        return false;
    }

    video_track->set_codec_id(codec_id.data());

    if (!codec_private.isEmpty() &&
        !video_track->SetCodecPrivate(reinterpret_cast<const quint8*>(codec_private.constData()),
                                      static_cast<quint64>(codec_private.size())))
    {
        LOG(ERROR) << "Unable to set video codec private data";
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool WebmFileWriter::writeFrame(
    std::string_view frame, NanoSeconds timestamp, quint64 track_num, bool is_key)
{
    if (frame.empty())
    {
        LOG(WARNING) << "Empty frame for track" << track_num;
        return false;
    }

    if (!segment_->AddFrame(reinterpret_cast<const quint8*>(frame.data()), frame.size(),
                            track_num, static_cast<quint64>(timestamp.count()), is_key))
    {
        LOG(ERROR) << "AddFrame failed";
        last_error_ = Error::WRITE_FILE;
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void WebmFileWriter::close()
{
    last_video_encoding_ = proto::video::ENCODING_UNKNOWN;
    last_frame_size_ = QSize();

    if (segment_)
    {
        // The last frame stays on the screen until the end of the recording.
        if (video_start_time_.has_value())
        {
            const MilliSeconds duration = DurationCast<MilliSeconds>(Clock::now() - *video_start_time_);
            segment_->set_duration(static_cast<double>(duration.count()));
        }

        // Everything libwebm has buffered goes out here, so this must happen before the file is
        // closed under it.
        if (!segment_->Finalize())
            LOG(ERROR) << "Segment finalize failed";

        segment_.reset();
    }

    video_start_time_.reset();
    audio_start_time_.reset();
    mkv_writer_.reset();

    audio_track_num_ = 0;
    video_track_num_ = 0;

    if (file_)
    {
        LOG(INFO) << "File closed";
        fclose(file_);
        file_ = nullptr;
    }
}
