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

#include "base/codec/video_encoder_vpx.h"

#include <QThread>

#include <libyuv/convert.h>
#include <libyuv/cpu_id.h>
#include <libyuv/planar_functions.h>

#include <algorithm>

#include "base/logging.h"
#include "base/time_types.h"
#include "base/codec/video_quality.h"
#include "base/desktop/frame.h"
#include "proto/desktop_video.h"

namespace {

// Defines the dimension of a macro block. This is used to compute the active map for the encoder.
const int kMacroBlockSize = 16;

// VP9 8-bit profiles for subsampled YUV and full-resolution RGB respectively.
const int kVp9I420ProfileNumber = 0;
const int kVp9I444ProfileNumber = 1;

const int kVp9Speed = 9;
const int kVp9KeyFrameSpeed = 7;

const quint32 kAutoQuality = 0;
const quint32 kMinQualityQuantizer = 50;
const quint32 kMaxQualityQuantizer = 8;

// Changes on less than 1/20 of the picture do not make the screen busy.
const qint64 kBusyAreaDivisor = 20;

//--------------------------------------------------------------------------------------------------
quint32 qualityToQuantizer(quint32 quality)
{
    if (quality == VideoQuality::kLossless)
        return 0;
    if (quality >= VideoQuality::kUltra)
        return VideoQuality::kUltraQuantizer;

    return kMinQualityQuantizer -
        (quality - 1) * (kMinQualityQuantizer - kMaxQualityQuantizer) / (VideoQuality::kHigh - 1);
}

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

    config->rc_dropframe_thresh = 0;
    config->rc_end_usage = VPX_CBR;
    config->rc_undershoot_pct = 50;
    config->rc_overshoot_pct = 50;
    config->rc_buf_sz = 1000;
    config->rc_buf_initial_sz = 500;
    config->rc_buf_optimal_sz = 600;
}

//--------------------------------------------------------------------------------------------------
void createImage(const QSize& size,
                 bool full_color,
                 std::unique_ptr<vpx_image_t>* out_image,
                 QByteArray* out_image_buffer)
{
    std::unique_ptr<vpx_image_t> image = std::make_unique<vpx_image_t>();

    memset(image.get(), 0, sizeof(vpx_image_t));

    image->d_w = image->w = static_cast<unsigned int>(size.width());
    image->d_h = image->h = static_cast<unsigned int>(size.height());

    image->fmt = full_color ? VPX_IMG_FMT_I444 : VPX_IMG_FMT_YV12;
    image->x_chroma_shift = image->y_chroma_shift = full_color ? 0 : 1;
    if (full_color)
    {
        image->cs = VPX_CS_SRGB;
        image->range = VPX_CR_FULL_RANGE;
        image->bit_depth = 8;
    }

    // libyuv's fast-path requires 16-byte aligned pointers and strides, so pad the Y, U and V
    // planes' strides to multiples of 16 bytes.
    const int y_stride = ((image->w - 1) & ~15) + 16;
    const int uv_unaligned_stride = y_stride >> image->x_chroma_shift;
    const int uv_stride = ((uv_unaligned_stride - 1) & ~15) + 16;

    // libvpx accesses the source image in macro blocks, and will over-read if the image is not
    // padded out to the next macroblock: crbug.com/119633.
    // Pad the Y, U and V planes' height out to compensate.
    // Assuming macroblocks are 16x16, aligning the planes' strides above also macroblock aligned
    // them.
    const int y_rows = ((image->h - 1) & ~(kMacroBlockSize - 1)) + kMacroBlockSize;
    const int uv_rows = y_rows >> image->y_chroma_shift;

    QByteArray image_buffer;

    // Allocate a YUV buffer large enough for the aligned data & padding.
    image_buffer.resize(static_cast<qsizetype>(y_stride) * y_rows +
                        2 * static_cast<qsizetype>(uv_stride) * uv_rows);

    // Reset image value to 128 so we just need to fill in the y plane.
    memset(image_buffer.data(), 128, image_buffer.size());

    // Fill in the information.
    image->planes[0] = reinterpret_cast<quint8*>(image_buffer.data());
    image->planes[1] = image->planes[0] + y_stride * y_rows;
    image->planes[2] = image->planes[1] + uv_stride * uv_rows;

    image->stride[0] = y_stride;
    image->stride[1] = image->stride[2] = uv_stride;

    *out_image = std::move(image);
    *out_image_buffer = std::move(image_buffer);
}

//--------------------------------------------------------------------------------------------------
int roundToTwosMultiple(int x)
{
    return x & (~1);
}

//--------------------------------------------------------------------------------------------------
QRect alignRect(const QRect& rect)
{
    int x = roundToTwosMultiple(rect.left());
    int y = roundToTwosMultiple(rect.top());
    int right = roundToTwosMultiple(rect.right() + 1);
    int bottom = roundToTwosMultiple(rect.bottom() + 1);

    return QRect(QPoint(x, y), QPoint(right + 1, bottom + 1));
}

} // namespace

//--------------------------------------------------------------------------------------------------
VideoEncoderVpx::VideoEncoderVpx()
    : VideoEncoder(proto::video::ENCODING_VP9)
{
    memset(&config_, 0, sizeof(config_));
    memset(&active_map_, 0, sizeof(active_map_));
}

//--------------------------------------------------------------------------------------------------
VideoEncoder::Result VideoEncoderVpx::encode(const Frame* frame, proto::video::Packet* packet)
{
    packet->set_encoding(encoding_);

    bool is_key_frame = isKeyFrameRequired();

    if (last_size_ != frame->size())
    {
        last_size_ = frame->size();

        createImage(last_size_, VideoQuality::isFullColor(quality_), &image_, &image_buffer_);
        createActiveMap(last_size_);

        if (!createVp9Codec(last_size_))
        {
            LOG(ERROR) << "Unable to create VP9 codec";
            last_size_ = QSize();
            return Result::PERMANENT_ERROR;
        }

        is_key_frame = true;
        pts_ = 0;
    }

    if (is_key_frame)
    {
        proto::video::Rect* video_rect = packet->mutable_format()->mutable_video_rect();
        video_rect->set_width(last_size_.width());
        video_rect->set_height(last_size_.height());
    }

    // Convert the updated capture data ready for encode.
    // Update active map based on updated region.
    const bool is_top_off_frame = prepareImageAndActiveMap(is_key_frame, frame, packet);

    // Apply active map to the encoder.
    vpx_codec_err_t ret = vpx_codec_control(codec_.get(), VP8E_SET_ACTIVEMAP, &active_map_);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP8E_SET_ACTIVEMAP) failed:" << ret;
        last_size_ = QSize();
        return Result::TEMPORARY_ERROR;
    }

    if (encode_buffer_.capacity())
    {
        encode_buffer_.resize(encode_buffer_.capacity());

        vpx_fixed_buf_t buffer;
        buffer.buf = encode_buffer_.data();
        buffer.sz = encode_buffer_.size();

        ret = vpx_codec_set_cx_data_buf(codec_.get(), &buffer, 0, 0);
        if (ret != VPX_CODEC_OK)
        {
            LOG(ERROR) << "vpx_codec_set_cx_data_buf failed:" << ret;
            last_size_ = QSize();
            return Result::TEMPORARY_ERROR;
        }
    }

    vpx_enc_frame_flags_t flags = 0;
    if (is_key_frame)
    {
        packet->set_flags(proto::video::PACKET_FLAG_IS_KEY_FRAME);
        flags |= VPX_EFLAG_FORCE_KF;
    }
    else if (!use_golden_frame_)
    {
        flags |= VP8_EFLAG_NO_REF_GF;
    }

    // From speed 8 VP9 picks the modes of a key frame the fast way and makes it much larger. Key
    // frames are rare, so they are encoded at a lower speed.
    if (is_key_frame)
    {
        ret = vpx_codec_control(codec_.get(), VP8E_SET_CPUUSED, kVp9KeyFrameSpeed);
        if (ret != VPX_CODEC_OK)
        {
            LOG(ERROR) << "vpx_codec_control(VP8E_SET_CPUUSED) failed:" << ret;
            last_size_ = QSize();
            return Result::TEMPORARY_ERROR;
        }
    }

    // Do the actual encoding.
    ret = vpx_codec_encode(codec_.get(),
                           image_.get(),
                           pts_,
                           static_cast<unsigned long>(frame_duration_us_),
                           flags,
                           VPX_DL_REALTIME);
    pts_ += frame_duration_us_;

    if (is_key_frame && vpx_codec_control(codec_.get(), VP8E_SET_CPUUSED, kVp9Speed) != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP8E_SET_CPUUSED) failed";
        last_size_ = QSize();
        return Result::TEMPORARY_ERROR;
    }

    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_encode failed:" << ret;
        last_size_ = QSize();
        return Result::TEMPORARY_ERROR;
    }

    int quantizer = 0;
    ret = vpx_codec_control(codec_.get(), VP8E_GET_LAST_QUANTIZER_64, &quantizer);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP8E_GET_LAST_QUANTIZER_64) failed:" << ret;
        top_off_region_.clear();
    }
    else if (is_top_off_frame)
    {
        checkTopOff(static_cast<quint32>(quantizer), is_key_frame);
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
            size_t frame_size = pkt->data.frame.sz;

            if (encode_buffer_.capacity() < frame_size)
                encode_buffer_.reserve(frame_size);

            encode_buffer_.resize(frame_size);

            if (encode_buffer_.data() != pkt->data.frame.buf)
                memcpy(encode_buffer_.data(), pkt->data.frame.buf, frame_size);

            packet->set_data(std::move(encode_buffer_));
            break;
        }
    }

    setKeyFrameRequired(false);
    return Result::SUCCESS;
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderVpx::setBandwidth(qint64 bandwidth)
{
    bandwidth_ = bandwidth;
    const quint32 previous_min_quantizer = min_quantizer_;

    if (bandwidth <= 0)
    {
        // Bandwidth is not measured yet - fall back to the conservative defaults.
        min_quantizer_ = 10;
        max_quantizer_ = 30;
        target_bitrate_kbps_ = 1000;
        use_golden_frame_ = true;
    }
    else
    {
        const quint64 budget_kbps = static_cast<quint64>(bandwidth) * 8 / 1000;
        target_bitrate_kbps_ = static_cast<quint32>(
            std::clamp<quint64>(budget_kbps, 100, VideoQuality::maxBitrateKbps(quality_)));

        // Without the golden reference VP9 spends ~10% less CPU, but its frames grow by 1-3%. Below
        // 2 MB/s sending the extra bytes takes longer than the CPU saves.
        use_golden_frame_ = bandwidth < 2 * 1024 * 1024;

        // Loosen the QP ceiling on low-bandwidth links so the encoder can compress aggressively,
        // tighten the floor on high-bandwidth links so it can spend bits on quality. The numbers
        // are picked to keep VP9 within its useful QP range (10..50 for floor, 25..50 for
        // ceiling) at every tier.
        if (bandwidth < 300 * 1024) // < 300 KB/s
        {
            min_quantizer_ = 16;
            max_quantizer_ = 50;
        }
        else if (bandwidth < 1024 * 1024) // < 1 MB/s
        {
            min_quantizer_ = 12;
            max_quantizer_ = 40;
        }
        else if (bandwidth < 2 * 1024 * 1024) // < 2 MB/s
        {
            min_quantizer_ = 10;
            max_quantizer_ = 32;
        }
        else
        {
            min_quantizer_ = 8;
            max_quantizer_ = 25;
        }
    }

    if (quality_ == VideoQuality::kUltra &&
        target_bitrate_kbps_ > VideoQuality::maxBitrateKbps(VideoQuality::kHigh))
    {
        // Let rate control spend the additional measured capacity on fine detail.
        min_quantizer_ = 2;
        max_quantizer_ = VideoQuality::kUltraQuantizer;
    }
    else if (quality_ != kAutoQuality)
    {
        min_quantizer_ = qualityToQuantizer(quality_);
        max_quantizer_ = min_quantizer_;
    }

    if (!codec_.get())
        return;

    // The whole picture was encoded above the new floor.
    if (min_quantizer_ < previous_min_quantizer)
    {
        top_off_region_ = QRect(QPoint(0, 0), last_size_);
        top_off_quantizer_ = max_quantizer_;
        top_off_stalled_frames_ = 0;
    }

    config_.rc_min_quantizer = min_quantizer_;
    config_.rc_max_quantizer = max_quantizer_;
    config_.rc_target_bitrate = target_bitrate_kbps_;

    vpx_codec_err_t ret = vpx_codec_enc_config_set(codec_.get(), &config_);
    if (ret != VPX_CODEC_OK)
        LOG(ERROR) << "vpx_codec_enc_config_set failed:" << ret;
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderVpx::createActiveMap(const QSize& size)
{
    active_map_.cols = static_cast<unsigned int>(
        (size.width() + kMacroBlockSize - 1) / kMacroBlockSize);
    active_map_.rows = static_cast<unsigned int>(
        (size.height() + kMacroBlockSize - 1) / kMacroBlockSize);

    active_map_buffer_.resize(active_map_.cols * active_map_.rows);
    active_map_.active_map = reinterpret_cast<quint8*>(active_map_buffer_.data());

    clearActiveMap();
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderVpx::setFrameRate(int fps)
{
    if (fps <= 0)
    {
        LOG(ERROR) << "Invalid frame rate:" << fps;
        return;
    }

    frame_duration_us_ = 1'000'000 / fps;
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderVpx::setQuality(quint32 quality)
{
    quality = VideoQuality::negotiated(quality, true);
    if (quality == quality_)
        return;

    // Recreate the codec and image together when the profile or lossless mode changes.
    // The next key frame must repopulate every plane, even on a stationary desktop.
    if (VideoQuality::isFullColor(quality_) || VideoQuality::isFullColor(quality))
    {
        codec_.reset();
        last_size_ = QSize();
        top_off_region_.clear();
    }

    quality_ = quality;
    setBandwidth(bandwidth_);
    setKeyFrameRequired(true);
}

//--------------------------------------------------------------------------------------------------
bool VideoEncoderVpx::isTopOffRequired() const
{
    return !top_off_region_.isEmpty();
}

//--------------------------------------------------------------------------------------------------
bool VideoEncoderVpx::createVp9Codec(const QSize& size)
{
    codec_.reset(new vpx_codec_ctx_t());

    // Configure the encoder.
    vpx_codec_iface_t* algo = vpx_codec_vp9_cx();

    vpx_codec_err_t ret = vpx_codec_enc_config_default(algo, &config_, 0);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_enc_config_default failed:" << ret;
        return false;
    }

    setCodecParameters(&config_, size);

    const int cpu_count = QThread::idealThreadCount();
    const int pixels = size.width() * size.height();

    int thread_count = 1;
    if (pixels >= 1280 * 720 && cpu_count > 4)
        thread_count = 4;
    else if (pixels >= 640 * 360 && cpu_count > 2)
        thread_count = 2;

    config_.g_threads = thread_count;

    const bool full_color = VideoQuality::isFullColor(quality_);
    config_.g_profile = full_color ? kVp9I444ProfileNumber : kVp9I420ProfileNumber;
    config_.rc_min_quantizer = min_quantizer_;
    config_.rc_max_quantizer = max_quantizer_;
    config_.rc_target_bitrate = target_bitrate_kbps_;

    ret = vpx_codec_enc_init(codec_.get(), algo, &config_, 0);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_enc_init failed:" << ret;
        return false;
    }

    if (full_color)
    {
        if (vpx_codec_control(codec_.get(), VP9E_SET_COLOR_SPACE, VPX_CS_SRGB) != VPX_CODEC_OK ||
            vpx_codec_control(codec_.get(), VP9E_SET_COLOR_RANGE, VPX_CR_FULL_RANGE) != VPX_CODEC_OK)
        {
            LOG(ERROR) << "Unable to signal full-range VP9 RGB";
            return false;
        }

        if (quality_ == VideoQuality::kLossless &&
            vpx_codec_control(codec_.get(), VP9E_SET_LOSSLESS, 1u) != VPX_CODEC_OK)
        {
            LOG(ERROR) << "Unable to enable lossless VP9";
            return false;
        }
    }

    // Set tile columns to match thread count: log2(thread_count).
    // 1 thread -> 0, 2 threads -> 1, 4 threads -> 2.
    ret = vpx_codec_control(codec_.get(), VP9E_SET_TILE_COLUMNS, thread_count >> 1);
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

    // Request the lowest-CPU usage that VP9 supports, which depends on whether we are encoding
    // lossy or lossless.
    ret = vpx_codec_control(codec_.get(), VP8E_SET_CPUUSED, kVp9Speed);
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

    // The loop filter takes a low contrast edge of the screen for a block artefact and smears it
    // over a dozen pixels.
    ret = vpx_codec_control(codec_.get(), VP9E_SET_DISABLE_LOOPFILTER, 2);
    if (ret != VPX_CODEC_OK)
    {
        LOG(ERROR) << "vpx_codec_control(VP9E_SET_DISABLE_LOOPFILTER) failed:" << ret;
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool VideoEncoderVpx::prepareImageAndActiveMap(
    bool is_key_frame, const Frame* frame, proto::video::Packet* packet)
{
    QRect image_rect(QPoint(0, 0), QSize(static_cast<int>(image_->w), static_cast<int>(image_->h)));
    Region updated_region;

    if (!is_key_frame)
    {
        static const int kPadding = 8;

        for (const auto& rect : frame->constUpdatedRegion())
        {
            // Pad each rectangle to avoid the block-artefact filters in libvpx from introducing
            // artefacts; VP9 includes up to 8px either side, so unchanged pixels up to that far
            // out may still be affected by the changes in the updated region, and so must be
            // listed in the active map. After padding we align each
            // rectangle to 16x16 active-map macroblocks. This implicitly ensures all rects have
            // even top-left coords, which is is required by ARGBToI420().
            QRect rect_with_padding =
                QRect(QPoint(rect.left() - kPadding, rect.top() - kPadding),
                      QPoint(rect.right() + kPadding, rect.bottom() + kPadding));

            updated_region += alignRect(rect_with_padding);
        }

        // Clip back to the screen dimensions, in case they're not macroblock aligned.
        // The conversion routines don't require even width & height, so this is safe even if the
        // source dimensions are not even.
        updated_region.intersect(image_rect);
    }
    else
    {
        updated_region = image_rect;
    }

    const int y_stride = image_->stride[0];
    const int uv_stride = image_->stride[1];
    quint8* y_data = image_->planes[0];
    quint8* u_data = image_->planes[1];
    quint8* v_data = image_->planes[2];
    qint64 updated_area = 0;

    for (const auto& rect : updated_region)
    {
        const int y_offset = y_stride * rect.y() + rect.x();
        const int width = rect.width();
        const int height = rect.height();

        if (image_->fmt == VPX_IMG_FMT_I444)
        {
            // VP9 sRGB maps Y/U/V to G/B/R. Keep the original 8-bit values, without a
            // YUV matrix conversion or chroma subsampling. Desktop alpha is not transmitted.
            const int uv_offset = uv_stride * rect.y() + rect.x();
            libyuv::SplitARGBPlane(frame->frameDataAtPos(rect.topLeft()), frame->stride(),
                                   v_data + uv_offset, uv_stride, y_data + y_offset, y_stride,
                                   u_data + uv_offset, uv_stride, nullptr, 0, width, height);
        }
        else
        {
            const int uv_offset = uv_stride * rect.y() / 2 + rect.x() / 2;
            libyuv::ARGBToI420(frame->frameDataAtPos(rect.topLeft()), frame->stride(),
                               y_data + y_offset, y_stride, u_data + uv_offset, uv_stride,
                               v_data + uv_offset, uv_stride, width, height);
        }

        updated_area += static_cast<qint64>(width) * height;
    }

    const qint64 image_area = static_cast<qint64>(image_rect.width()) * image_rect.height();
    const bool is_top_off_frame = is_key_frame || updated_area * kBusyAreaDivisor < image_area;

    // Small changes keep the stall count, or a screen that always has them would never stop.
    if (is_key_frame || !is_top_off_frame || top_off_region_.isEmpty())
    {
        top_off_quantizer_ = max_quantizer_;
        top_off_stalled_frames_ = 0;
    }

    if (is_key_frame)
        top_off_region_ = image_rect;
    else
        top_off_region_ += updated_region;

    const Region& active_region = is_top_off_frame ? top_off_region_ : updated_region;

    clearActiveMap();

    for (const auto& rect : active_region)
    {
        addRectToActiveMap(rect);

        proto::video::Rect* dirty_rect = packet->add_dirty_rect();
        dirty_rect->set_x(rect.x());
        dirty_rect->set_y(rect.y());
        dirty_rect->set_width(rect.width());
        dirty_rect->set_height(rect.height());
    }

    return is_top_off_frame;
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderVpx::checkTopOff(quint32 quantizer, bool is_key_frame)
{
    if (quantizer <= min_quantizer_)
    {
        top_off_region_.clear();
        return;
    }

    // A key frame and the frames at the ceiling pay for earlier bits, so they are not counted.
    if (is_key_frame)
        return;

    const qint64 stalled_frames_limit = MicroSeconds(Seconds(1)).count() / frame_duration_us_;

    if (quantizer < top_off_quantizer_ || quantizer >= max_quantizer_)
    {
        top_off_quantizer_ = quantizer;
        top_off_stalled_frames_ = 0;
    }
    else if (++top_off_stalled_frames_ >= stalled_frames_limit)
    {
        LOG(INFO) << "Top-off stopped at quantizer" << quantizer;
        top_off_region_.clear();
    }
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderVpx::addRectToActiveMap(const QRect& rect)
{
    int left = rect.left() / kMacroBlockSize;
    int top = rect.top() / kMacroBlockSize;
    int right = rect.right() / kMacroBlockSize;
    int bottom = rect.bottom() / kMacroBlockSize;

    quint8* map = active_map_.active_map + static_cast<quint32>(top) * active_map_.cols;

    for (int y = top; y <= bottom; ++y)
    {
        for (int x = left; x <= right; ++x)
            map[x] = 1;

        map += active_map_.cols;
    }
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderVpx::clearActiveMap()
{
    memset(active_map_buffer_.data(), 0, active_map_buffer_.size());
}
