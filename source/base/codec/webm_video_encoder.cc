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

#include <libyuv/convert.h>
#include <libyuv/planar_functions.h>

#include <algorithm>

#include "base/logging.h"
#include "base/time_types.h"
#include "proto/desktop_video.h"

namespace {

const MilliSeconds kTargetFrameInterval{ 80 };

//--------------------------------------------------------------------------------------------------
void setCodecParameters(vpx_codec_enc_cfg_t* config, const QSize& size)
{
    // Use millisecond granularity time base.
    config->g_timebase.num = 1;
    config->g_timebase.den = static_cast<int>(MicroSeconds(Seconds(1)).count());

    config->g_w = static_cast<unsigned int>(size.width());
    config->g_h = static_cast<unsigned int>(size.height());
    config->g_pass = VPX_RC_ONE_PASS;

    // Start emitting packets immediately.
    config->g_lag_in_frames = 0;

    // Since the transport layer is reliable, keyframes should not be necessary.
    // However, due to crbug.com/440223, decoding fails after 30,000 non-key
    // frames, so take the hit of an "unnecessary" key-frame every 10,000 frames.
    config->kf_min_dist = 10000;
    config->kf_max_dist = 10000;

    const int cpu_count = QThread::idealThreadCount();
    const qint64 pixels = static_cast<qint64>(size.width()) * size.height();

    config->g_threads = 1;
    if (pixels >= 1280 * 720 && cpu_count > 4)
        config->g_threads = 4;
    else if (pixels >= 640 * 360 && cpu_count > 2)
        config->g_threads = 2;

    // Do not drop any frames at encoder.
    config->rc_dropframe_thresh = 0;

    // We do not want variations in bandwidth.
    config->rc_end_usage = VPX_CBR;
    config->rc_undershoot_pct = 100;
    config->rc_overshoot_pct = 15;
}

} // namespace

//--------------------------------------------------------------------------------------------------
WebmVideoEncoder::WebmVideoEncoder()
{
    LOG(INFO) << "Ctor";
    memset(&config_, 0, sizeof(config_));
}

//--------------------------------------------------------------------------------------------------
WebmVideoEncoder::~WebmVideoEncoder()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
bool WebmVideoEncoder::encode(const VideoDecoder::YuvView& frame, proto::video::Packet* packet)
{
    if (!packet || !frame.isValid())
        return false;

    // libvpx requires a shared U/V stride when reading planar images.
    if (frame.format() == VideoDecoder::YuvView::Format::I420 &&
        frame.planeStride(1) != frame.planeStride(2))
    {
        return false;
    }

    packet->set_encoding(proto::video::ENCODING_VP9);

    if (last_frame_size_ != frame.size())
    {
        LOG(INFO) << "Frame size changed to" << frame.size();
        last_frame_size_ = frame.size();

        converted_.reset();

        if (!createCodec())
        {
            LOG(ERROR) << "createCodec failed";
            last_frame_size_ = QSize();
            return false;
        }

        proto::video::Rect* video_rect = packet->mutable_format()->mutable_video_rect();
        video_rect->set_width(last_frame_size_.width());
        video_rect->set_height(last_frame_size_.height());
    }

    // The recording always uses profile 0, even when the desktop switches profiles in place.
    vpx_image_t view = {};
    vpx_image_t* image = &view;
    if (frame.format() == VideoDecoder::YuvView::Format::GBR444)
    {
        if (!convertGbrToI420(frame))
        {
            last_frame_size_ = QSize();
            return false;
        }
        image = converted_.get();
    }
    else
    {
        view.d_w = view.w = config_.g_w;
        view.d_h = view.h = config_.g_h;
        view.fmt = VPX_IMG_FMT_I420;
        view.bit_depth = 8;
        view.x_chroma_shift = view.y_chroma_shift = 1;
        for (int i = 0; i < 3; ++i)
        {
            view.planes[i] = const_cast<quint8*>(frame.planeData(i));
            view.stride[i] = frame.planeStride(i);
        }
    }

    // Do the actual encoding.
    vpx_codec_err_t ret = vpx_codec_encode(
        codec_.get(),
        image,
        0, // pts
        static_cast<unsigned long>(MicroSeconds(kTargetFrameInterval).count()),
        0, // flags
        VPX_DL_REALTIME);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_encode failed";
        return false;
    }

    // Read the encoded data.
    vpx_codec_iter_t iter = nullptr;

    while (true)
    {
        const vpx_codec_cx_pkt_t* pkt = vpx_codec_get_cx_data(codec_.get(), &iter);
        if (!pkt)
            break;

        if (pkt->kind == VPX_CODEC_CX_FRAME_PKT)
        {
            packet->set_data(pkt->data.frame.buf, pkt->data.frame.sz);
            break;
        }
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool WebmVideoEncoder::convertGbrToI420(const VideoDecoder::YuvView& frame)
{
    const int width = frame.size().width();
    const int height = frame.size().height();
    const int stride = width * 4;
    if (!converted_)
    {
        // Keep both dimensions padded to whole macroblocks for libvpx's block reads.
        // The 32-byte stride alignment also aligns the half-width chroma rows.
        const unsigned int rows = (config_.g_h + 15u) & ~15u;
        converted_.reset(vpx_img_alloc(nullptr, VPX_IMG_FMT_I420, config_.g_w, rows, 32));
        if (!converted_)
            return false;

        converted_->d_h = config_.g_h;
        for (int i = 0; i < 3; ++i)
        {
            const size_t plane_rows = i == 0 ? rows : rows / 2;
            memset(converted_->planes[i], 128, plane_rows * converted_->stride[i]);
        }
        argb_rows_.resize(stride * 2);
    }

    // One row pair at a time gives libyuv both rows for 2x2 chroma averaging without a
    // full-frame ARGB buffer. A final unpaired row is handled by ARGBToI420.
    auto* argb = reinterpret_cast<quint8*>(argb_rows_.data());
    vpx_image_t& dst = *converted_;
    for (int y = 0; y < height; y += 2)
    {
        const int rows = std::min(2, height - y);
        libyuv::MergeARGBPlane(frame.planeDataAt(2, 0, y), frame.planeStride(2),
                               frame.planeDataAt(0, 0, y), frame.planeStride(0),
                               frame.planeDataAt(1, 0, y), frame.planeStride(1),
                               nullptr, 0, argb, stride, width, rows);

        const qint64 offset_y = static_cast<qint64>(y) * dst.stride[0];
        const qint64 offset_uv = static_cast<qint64>(y / 2) * dst.stride[1];
        if (libyuv::ARGBToI420(argb, stride,
                               dst.planes[0] + offset_y, dst.stride[0],
                               dst.planes[1] + offset_uv, dst.stride[1],
                               dst.planes[2] + offset_uv, dst.stride[2], width, rows) != 0)
        {
            return false;
        }
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool WebmVideoEncoder::createCodec()
{
    codec_.reset(new vpx_codec_ctx_t());

    // Configure the encoder.
    vpx_codec_iface_t* algo = vpx_codec_vp9_cx();

    vpx_codec_err_t ret = vpx_codec_enc_config_default(algo, &config_, 0);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_enc_config_default failed";
        return false;
    }

    setCodecParameters(&config_, last_frame_size_);

    // Profile 0 is for I420 source frames.
    config_.g_profile = 0;

    // To enable remoting to be highly interactive and allow the target bitrate to be met, we relax
    // the max quantizer. The quality will get topped-off in subsequent frames.
    config_.rc_min_quantizer = 20;
    config_.rc_max_quantizer = 30;

    // In the absence of a good bandwidth estimator set the target bitrate to a
    // conservative default.
    config_.rc_target_bitrate = 1000;

    ret = vpx_codec_enc_init(codec_.get(), algo, &config_, 0);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_enc_init failed:" << ret;
        return false;
    }

    // Set tile columns to match thread count: log2(thread_count).
    // 1 thread -> 0, 2 threads -> 1, 4 threads -> 2.
    ret = vpx_codec_control(codec_.get(), VP9E_SET_TILE_COLUMNS, static_cast<int>(config_.g_threads >> 1));
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP9E_SET_TILE_COLUMNS) failed:" << ret;
        return false;
    }

    // Enable row-based multithreading for additional parallelism within tile columns.
    ret = vpx_codec_control(codec_.get(), VP9E_SET_ROW_MT, 1);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP9E_SET_ROW_MT) failed:" << ret;
        return false;
    }

    // Value of 9 will have the smallest CPU load.
    ret = vpx_codec_control(codec_.get(), VP8E_SET_CPUUSED, 9);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP8E_SET_CPUUSED) failed:" << ret;
        return false;
    }

    ret = vpx_codec_control(codec_.get(), VP9E_SET_TUNE_CONTENT, VP9E_CONTENT_SCREEN);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP9E_SET_TUNE_CONTENT) failed:" << ret;
        return false;
    }

    // Use the lowest level of noise sensitivity so as to spend less time on motion estimation and
    // inter-prediction mode.
    ret = vpx_codec_control(codec_.get(), VP9E_SET_NOISE_SENSITIVITY, 0);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP9E_SET_NOISE_SENSITIVITY) failed:" << ret;
        return false;
    }

    return true;
}
