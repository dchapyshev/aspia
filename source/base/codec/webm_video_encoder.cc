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

#include "base/codec/webm_video_encoder.h"

#include <QThread>

#include <aom/aom_encoder.h>
#include <aom/aomcx.h>

#include <bit>
#include <utility>

#include "base/logging.h"
#include "base/time_types.h"
#include "proto/desktop_video.h"

namespace {

const MilliSeconds kTargetFrameInterval{ 80 };

//--------------------------------------------------------------------------------------------------
int threadCount(const QSize& size)
{
    const int cpu_count = QThread::idealThreadCount();
    const int pixels = size.width() * size.height();

    if (pixels >= 1280 * 720 && cpu_count > 4)
        return 4;

    if (pixels >= 640 * 360 && cpu_count > 2)
        return 2;

    return 1;
}

} // namespace

//--------------------------------------------------------------------------------------------------
WebmVideoEncoder::WebmVideoEncoder()
{
    LOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
WebmVideoEncoder::~WebmVideoEncoder()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
bool WebmVideoEncoder::encode(const VideoDecoder::YuvView& frame, proto::video::Packet* packet)
{
    DCHECK(packet);

    packet->set_encoding(proto::video::ENCODING_AV1);

    if (last_frame_size_ != frame.size())
    {
        LOG(INFO) << "Frame size changed to" << frame.size();
        last_frame_size_ = frame.size();

        if (!createCodec())
        {
            LOG(ERROR) << "createCodec failed";
            return false;
        }

        proto::video::Rect* video_rect = packet->mutable_format()->mutable_video_rect();
        video_rect->set_width(last_frame_size_.width());
        video_rect->set_height(last_frame_size_.height());
    }

    // The frame is fed to the encoder straight from the decoder's planes.
    aom_image_t image;
    if (!aom_img_wrap(&image, AOM_IMG_FMT_I420, static_cast<unsigned int>(last_frame_size_.width()),
                      static_cast<unsigned int>(last_frame_size_.height()), 1,
                      const_cast<quint8*>(frame.planeData(0))))
    {
        LOG(ERROR) << "aom_img_wrap failed";
        return false;
    }

    for (int i = 0; i < 3; ++i)
    {
        image.planes[i] = const_cast<quint8*>(frame.planeData(i));
        image.stride[i] = frame.planeStride(i);
    }

    // Do the actual encoding.
    aom_codec_err_t ret = aom_codec_encode(
        codec_.get(), &image, pts_, static_cast<unsigned long>(kTargetFrameInterval.count()), 0);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_encode failed:" << aom_codec_err_to_string(ret);
        return false;
    }

    pts_ += kTargetFrameInterval.count();

    // Read the encoded data.
    aom_codec_iter_t iter = nullptr;

    while (const aom_codec_cx_pkt_t* pkt = aom_codec_get_cx_data(codec_.get(), &iter))
    {
        if (pkt->kind == AOM_CODEC_CX_FRAME_PKT)
        {
            packet->set_data(pkt->data.frame.buf, pkt->data.frame.sz);
            break;
        }
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool WebmVideoEncoder::createCodec()
{
    codec_.reset();
    pts_ = 0;

    aom_codec_iface_t* algo = aom_codec_av1_cx();
    aom_codec_enc_cfg_t config;

    aom_codec_err_t ret = aom_codec_enc_config_default(algo, &config, AOM_USAGE_REALTIME);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_enc_config_default failed:" << aom_codec_err_to_string(ret);
        return false;
    }

    const int thread_count = threadCount(last_frame_size_);

    config.g_w = static_cast<unsigned int>(last_frame_size_.width());
    config.g_h = static_cast<unsigned int>(last_frame_size_.height());
    config.g_threads = static_cast<unsigned int>(thread_count);
    config.g_timebase.num = 1;
    config.g_timebase.den = 1000;
    config.kf_mode = AOM_KF_DISABLED;
    config.rc_min_quantizer = 20;
    config.rc_max_quantizer = 30;
    config.rc_target_bitrate = 1000;

    // If there is an error, aom_codec_enc_init() releases the context.
    std::unique_ptr<aom_codec_ctx_t> codec = std::make_unique<aom_codec_ctx_t>();

    ret = aom_codec_enc_init(codec.get(), algo, &config, 0);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_enc_init failed:" << aom_codec_err_to_string(ret);
        return false;
    }

    codec_.reset(codec.release());

    const int log2_threads = std::bit_width(static_cast<quint32>(thread_count)) - 1;
    const int log2_columns = (log2_threads + 1) / 2;

    const std::pair<int, int> controls[] =
    {
        { AOME_SET_CPUUSED, 11 },
        { AV1E_SET_TUNE_CONTENT, AOM_CONTENT_SCREEN },
        { AV1E_SET_CDF_UPDATE_MODE, 2 },
        { AV1E_SET_TILE_COLUMNS, log2_columns },
        { AV1E_SET_TILE_ROWS, log2_threads - log2_columns }
    };

    for (const auto& [id, value] : controls)
    {
        ret = aom_codec_control(codec_.get(), id, value);
        if (ret != AOM_CODEC_OK)
        {
            LOG(ERROR) << "aom_codec_control failed (id=" << id << "value=" << value << "):"
                       << aom_codec_err_to_string(ret);
            return false;
        }
    }

    return true;
}
