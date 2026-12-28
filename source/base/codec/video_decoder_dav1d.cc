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

#include "base/codec/video_decoder_dav1d.h"

#include <QThread>

#include "base/logging.h"
#include "proto/desktop_video.h"

#include <dav1d/dav1d.h>

namespace {

class ScopedDav1dData
{
public:
    ScopedDav1dData() = default;
    ~ScopedDav1dData() { dav1d_data_unref(&data_); }

    Dav1dData* get() { return &data_; }
    size_t size() const { return data_.sz; }

private:
    Dav1dData data_ = {};

    Q_DISABLE_COPY_MOVE(ScopedDav1dData)
};

//--------------------------------------------------------------------------------------------------
void logCallback(void* /* cookie */, const char* format, va_list args)
{
    LOG(WARNING) << "dav1d:" << QString::vasprintf(format, args).trimmed();
}

} // namespace

//--------------------------------------------------------------------------------------------------
VideoDecoderDav1d::VideoDecoderDav1d()
    : picture_(std::make_unique<Dav1dPicture>())
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
VideoDecoderDav1d::~VideoDecoderDav1d()
{
    LOG(TRACE) << "Dtor";
    dav1d_picture_unref(picture_.get());
    dav1d_close(&context_);
}

//--------------------------------------------------------------------------------------------------
// static
std::unique_ptr<VideoDecoderDav1d> VideoDecoderDav1d::create()
{
    std::unique_ptr<VideoDecoderDav1d> instance(new VideoDecoderDav1d());
    if (!instance->initialize())
        return nullptr;
    return instance;
}

//--------------------------------------------------------------------------------------------------
VideoDecoder::Result VideoDecoderDav1d::decode(const proto::video::Packet& packet)
{
    const QSize size = frameSize(packet);
    if (size.isEmpty())
    {
        LOG(ERROR) << "Unknown frame size";
        return Result::TEMPORARY_ERROR;
    }

    frame_.reset(size);
    dav1d_picture_unref(picture_.get());

    // The decoder can keep the data after dav1d_send_data() is completed.
    ScopedDav1dData data;
    quint8* buffer = dav1d_data_create(data.get(), packet.data().size());
    if (!buffer)
    {
        LOG(ERROR) << "dav1d_data_create failed for" << packet.data().size() << "bytes";
        return Result::TEMPORARY_ERROR;
    }
    memcpy(buffer, packet.data().data(), packet.data().size());

    int get_result = DAV1D_ERR(EAGAIN);

    while (data.size() > 0 || get_result == 0)
    {
        if (data.size() > 0)
        {
            const int send_result = dav1d_send_data(context_, data.get());
            if (send_result != 0 && send_result != DAV1D_ERR(EAGAIN))
            {
                LOG(ERROR) << "dav1d_send_data failed:" << send_result;
                return Result::TEMPORARY_ERROR;
            }
        }

        Dav1dPicture picture = {};

        get_result = dav1d_get_picture(context_, &picture);
        if (get_result == DAV1D_ERR(EAGAIN))
            continue;

        if (get_result != 0)
        {
            LOG(ERROR) << "dav1d_get_picture failed:" << get_result;
            return Result::TEMPORARY_ERROR;
        }

        dav1d_picture_unref(picture_.get());
        *picture_ = picture;
    }

    if (!picture_->data[0])
    {
        LOG(ERROR) << "No video frame decoded";
        return Result::TEMPORARY_ERROR;
    }

    const Dav1dPixelLayout layout = picture_->p.layout;

    if ((layout != DAV1D_PIXEL_LAYOUT_I420 && layout != DAV1D_PIXEL_LAYOUT_I444) || picture_->p.bpc != 8)
    {
        LOG(ERROR) << "Unexpected pixel format from dav1d:" << layout << "bpc:" << picture_->p.bpc;
        return Result::TEMPORARY_ERROR;
    }

    if (QSize(picture_->p.w, picture_->p.h) != size)
    {
        LOG(ERROR) << "Size of the encoded frame doesn't match size in the header";
        return Result::TEMPORARY_ERROR;
    }

    frame_.setFormat((layout == DAV1D_PIXEL_LAYOUT_I444) ? YuvView::Format::I444 : YuvView::Format::I420);

    const int y_stride = static_cast<int>(picture_->stride[0]);
    const int uv_stride = static_cast<int>(picture_->stride[1]);

    frame_.setPlane(0, static_cast<const quint8*>(picture_->data[0]), y_stride);
    frame_.setPlane(1, static_cast<const quint8*>(picture_->data[1]), uv_stride);
    frame_.setPlane(2, static_cast<const quint8*>(picture_->data[2]), uv_stride);

    return Result::SUCCESS;
}

//--------------------------------------------------------------------------------------------------
bool VideoDecoderDav1d::initialize()
{
    static const unsigned int kMaxFrameSize = 16384 * 16384;

    Dav1dSettings settings;
    dav1d_default_settings(&settings);

    settings.n_threads = std::clamp(QThread::idealThreadCount() / 2, 2, 8);
    settings.max_frame_delay = 1;
    settings.frame_size_limit = kMaxFrameSize;
    settings.logger.callback = logCallback;

    LOG(INFO) << "AV1 Init (thread_count=" << settings.n_threads << ")";

    const int ret = dav1d_open(&context_, &settings);
    if (ret != 0)
    {
        LOG(ERROR) << "dav1d_open failed:" << ret;
        return false;
    }

    return true;
}
