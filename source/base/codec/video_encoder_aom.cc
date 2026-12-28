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

#include "base/codec/video_encoder_aom.h"

#include <QThread>

#include <libyuv/compare.h>
#include <libyuv/convert.h>
#include <libyuv/convert_from_argb.h>

#include "base/logging.h"
#include "base/desktop/frame.h"
#include "proto/desktop_video.h"

namespace {

const int kMacroBlockSize = 16;

const quint32 kAutoQuality = 0;
const quint32 kMaxQuality = 10;
const quint32 kMinQualityQuantizer = 50;
const quint32 kMaxQualityQuantizer = 8;

// The screen is not busy if the changes are on less than 5% of the picture.
const qint64 kBusyAreaDivisor = 20;

// The time between two frames of a video is less than this.
const qint64 kStillTimeMs = 100;

// A small frame uses less than 25 percent of the bytes that the bandwidth gives for one frame.
const quint64 kSmallFrameDivisor = 4;

const quint32 kHashingSeed = 5381;

// The scroll detection compares the pixel rows of the changed area in these strips.
const int kStripCount = 8;
const int kStripWidth = 64;

//--------------------------------------------------------------------------------------------------
quint32 qualityToQuantizer(quint32 quality)
{
    return kMinQualityQuantizer -
        (quality - 1) * (kMinQualityQuantizer - kMaxQualityQuantizer) / (kMaxQuality - 1);
}

//--------------------------------------------------------------------------------------------------
int threadCount(const QSize& size)
{
    const int max_side = std::max(size.width(), size.height());
    int thread_count = 1;

    if (max_side >= 5120)
        thread_count = 32;
    else if (max_side >= 3840)
        thread_count = 16;
    else if (max_side >= 2560)
        thread_count = 8;
    else if (max_side >= 1280)
        thread_count = 4;
    else if (max_side >= 720)
        thread_count = 2;

    return std::min(thread_count, (QThread::idealThreadCount() + 1) / 2);
}

//--------------------------------------------------------------------------------------------------
bool setControl(aom_codec_ctx_t* codec, int id, int value)
{
    aom_codec_err_t ret = aom_codec_control(codec, id, value);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_control failed (id=" << id << "value=" << value << "):"
                   << aom_codec_err_to_string(ret);
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
quint32 blockHash(const aom_image_t& image, int column, int row)
{
    const int left = column * kMacroBlockSize;
    const int top = row * kMacroBlockSize;
    const int width = std::min(kMacroBlockSize, static_cast<int>(image.d_w) - left);
    const int height = std::min(kMacroBlockSize, static_cast<int>(image.d_h) - top);
    const int stride = image.stride[AOM_PLANE_Y];
    const quint8* source = image.planes[AOM_PLANE_Y] + top * stride + left;
    quint8 block[kMacroBlockSize * kMacroBlockSize] = {};

    for (int y = 0; y < height; ++y)
        memcpy(block + y * kMacroBlockSize, source + y * stride, static_cast<size_t>(width));

    return libyuv::HashDjb2(block, sizeof(block), kHashingSeed);
}

//--------------------------------------------------------------------------------------------------
quint32 rowHash(const aom_image_t& image, const QRect& rect, int strip, int row)
{
    const int step = rect.width() / kStripCount;
    const quint8* source = image.planes[AOM_PLANE_Y] + (rect.top() + row) * image.stride[AOM_PLANE_Y] +
        rect.left() + strip * step;

    return libyuv::HashDjb2(source, static_cast<quint64>(std::min(kStripWidth, step)), kHashingSeed);
}

//--------------------------------------------------------------------------------------------------
void rowHashes(const aom_image_t& image, const QRect& rect, std::vector<quint32>* hashes)
{
    hashes->clear();
    hashes->reserve(static_cast<size_t>(kStripCount * rect.height()));

    for (int strip = 0; strip < kStripCount; ++strip)
    {
        for (int row = 0; row < rect.height(); ++row)
            hashes->emplace_back(rowHash(image, rect, strip, row));
    }
}

//--------------------------------------------------------------------------------------------------
// Gives true if |rect| of |image| shows the rows of |old_hashes| at a different height.
bool isScrolled(
    const aom_image_t& image, const QRect& rect, const std::vector<quint32>& old_hashes, std::vector<int>* matches)
{
    static const int kRowStep = 4;
    static const int kMinMatchDivisor = 4;
    static const quint32 kTableSize = 4096;
    static const int kNoRow = -1;
    static const int kManyRows = -2;

    const int height = rect.height();
    std::array<int, kTableSize> table;
    int max_matches = 0;
    int changed_rows = 0;

    matches->assign(static_cast<size_t>(2 * height), 0);

    auto tableIndex = [](quint32 hash) { return (hash ^ (hash >> 15)) % kTableSize; };

    for (int strip = 0; strip < kStripCount; ++strip)
    {
        const quint32* old_rows = old_hashes.data() + strip * height;
        std::fill(table.begin(), table.end(), kNoRow);

        for (int row = 0; row < height; ++row)
        {
            int& cell = table[tableIndex(old_rows[row])];
            cell = (cell == kNoRow) ? row : kManyRows;
        }

        for (int row = 0; row < height; row += kRowStep)
        {
            const quint32 hash = rowHash(image, rect, strip, row);
            const int old_row = table[tableIndex(hash)];

            // Empty rows are frequent and do not show the direction of a scroll.
            if (hash == old_rows[row] || old_row == kManyRows)
                continue;

            ++changed_rows;

            if (old_row != kNoRow && old_rows[old_row] == hash)
                max_matches = std::max(max_matches, ++(*matches)[static_cast<size_t>(old_row - row + height)]);
        }
    }

    return max_matches * kMinMatchDivisor > changed_rows;
}

} // namespace

//--------------------------------------------------------------------------------------------------
VideoEncoderAom::VideoEncoderAom()
    : VideoEncoder(proto::video::ENCODING_AV1)
{
    memset(&config_, 0, sizeof(config_));
    memset(&active_map_, 0, sizeof(active_map_));
}

//--------------------------------------------------------------------------------------------------
VideoEncoder::Result VideoEncoderAom::encode(const Frame* frame, proto::video::Packet* packet)
{
    packet->set_encoding(encoding_);

    bool is_key_frame = isKeyFrameRequired();

    if (last_size_ != frame->size())
    {
        last_size_ = frame->size();

        if (!createImage(last_size_) || !createCodec(last_size_))
        {
            LOG(ERROR) << "Unable to create AV1 codec for" << last_size_;
            return Result::PERMANENT_ERROR;
        }

        createActiveMap(last_size_);

        is_key_frame = true;
        pts_ = 0;
    }

    // Before the still time, a top-off frame gets the quantizer of the last frame and the picture
    // stays almost the same.
    if (!is_key_frame && frame->constUpdatedRegion().isEmpty() &&
        (still_frames_ + 1) * frame_duration_ms_ < kStillTimeMs)
    {
        ++still_frames_;
        return Result::SKIPPED;
    }

    if (is_key_frame)
    {
        proto::video::Rect* video_rect = packet->mutable_format()->mutable_video_rect();
        video_rect->set_width(last_size_.width());
        video_rect->set_height(last_size_.height());

        packet->set_flags(proto::video::PACKET_FLAG_IS_KEY_FRAME);
    }

    // This is the largest quantizer of the frames that wait for the top-off.
    const quint32 pending_quantizer = isTopOffRequired() ? top_off_quantizer_ : 0;

    bool is_scrolled = false;
    const bool is_top_off_frame = prepareImageAndActiveMap(is_key_frame, frame, packet, &is_scrolled);

    if (!updateReferences(is_key_frame, is_top_off_frame, is_scrolled, frame))
    {
        last_size_ = QSize();
        return Result::TEMPORARY_ERROR;
    }

    updateConfig(is_key_frame, is_top_off_frame, frame, *packet);

    // The codec does not use the active map for key frames.
    if (!is_key_frame)
    {
        aom_codec_err_t ret = aom_codec_control(codec_.get(), AOME_SET_ACTIVEMAP, &active_map_);
        if (ret != AOM_CODEC_OK)
        {
            LOG(ERROR) << "aom_codec_control(AOME_SET_ACTIVEMAP) failed:" << aom_codec_err_to_string(ret);
            last_size_ = QSize();
            return Result::TEMPORARY_ERROR;
        }
    }

    aom_codec_err_t ret = aom_codec_encode(codec_.get(), image_.get(), pts_,
        static_cast<unsigned long>(frame_duration_ms_), is_key_frame ? AOM_EFLAG_FORCE_KF : 0);
    pts_ += frame_duration_ms_;

    if (ret != AOM_CODEC_OK)
    {
        const char* error_detail = aom_codec_error_detail(codec_.get());

        LOG(ERROR) << "aom_codec_encode failed:" << aom_codec_err_to_string(ret) << "\n"
                   << "Details:" << (error_detail ? error_detail : "(NULL)");
        last_size_ = QSize();
        return Result::TEMPORARY_ERROR;
    }

    aom_codec_iter_t iter = nullptr;

    while (const aom_codec_cx_pkt_t* pkt = aom_codec_get_cx_data(codec_.get(), &iter))
    {
        if (pkt->kind == AOM_CODEC_CX_FRAME_PKT)
        {
            encode_buffer_.assign(static_cast<const char*>(pkt->data.frame.buf), pkt->data.frame.sz);
            packet->set_data(std::move(encode_buffer_));
            break;
        }
    }

    if (packet->data().empty())
    {
        LOG(ERROR) << "No encoded data";
        last_size_ = QSize();
        return Result::TEMPORARY_ERROR;
    }

    int quantizer = 0;
    ret = aom_codec_control(codec_.get(), AOME_GET_LAST_QUANTIZER_64, &quantizer);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_control(AOME_GET_LAST_QUANTIZER_64) failed:" << aom_codec_err_to_string(ret);
        top_off_region_.clear();
    }
    else if (is_top_off_frame)
    {
        checkTopOff(static_cast<quint32>(quantizer), is_key_frame);
    }
    else
    {
        top_off_quantizer_ = std::max(pending_quantizer, static_cast<quint32>(quantizer));
    }

    if (is_key_frame || !is_top_off_frame)
    {
        const quint64 frame_budget = target_bitrate_kbps_ * static_cast<quint64>(frame_duration_ms_) / 8;
        is_last_change_small_ = packet->data().size() * kSmallFrameDivisor <= frame_budget;
    }

    setKeyFrameRequired(false);
    return Result::SUCCESS;
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderAom::setBandwidth(qint64 bandwidth)
{
    const quint32 previous_min_quantizer = min_quantizer_;

    if (bandwidth <= 0)
    {
        min_quantizer_ = 10;
        max_quantizer_ = 30;
        target_bitrate_kbps_ = 1000;
    }
    else
    {
        const quint64 budget_kbps = static_cast<quint64>(bandwidth) * 8 / 1000;
        target_bitrate_kbps_ = static_cast<quint32>(std::clamp<quint64>(budget_kbps, 100, 16000));

        if (bandwidth < 300 * 1024)
        {
            min_quantizer_ = 16;
            max_quantizer_ = 50;
        }
        else if (bandwidth < 1024 * 1024)
        {
            min_quantizer_ = 12;
            max_quantizer_ = 40;
        }
        else if (bandwidth < 2 * 1024 * 1024)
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

    if (quality_ != kAutoQuality)
    {
        min_quantizer_ = qualityToQuantizer(quality_);
        max_quantizer_ = min_quantizer_;
    }

    if (!codec_)
        return;

    // The quantizer of the picture is larger than the new minimum.
    if (min_quantizer_ < previous_min_quantizer)
    {
        top_off_region_ = QRect(QPoint(0, 0), last_size_);
        top_off_quantizer_ = max_quantizer_;
        top_off_stalled_frames_ = 0;
    }

    config_.rc_min_quantizer = min_quantizer_;
    config_.rc_max_quantizer = max_quantizer_;
    config_.rc_target_bitrate = target_bitrate_kbps_;

    aom_codec_err_t ret = aom_codec_enc_config_set(codec_.get(), &config_);
    if (ret != AOM_CODEC_OK)
        LOG(ERROR) << "aom_codec_enc_config_set failed:" << aom_codec_err_to_string(ret);
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderAom::setFrameRate(int fps)
{
    if (fps <= 0)
    {
        LOG(ERROR) << "Invalid frame rate:" << fps;
        return;
    }

    frame_duration_ms_ = std::max(1000 / fps, 1);
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderAom::setQuality(quint32 quality)
{
    quality_ = std::min(quality, kMaxQuality);
}

//--------------------------------------------------------------------------------------------------
bool VideoEncoderAom::isTopOffRequired() const
{
    return !top_off_region_.isEmpty();
}

//--------------------------------------------------------------------------------------------------
bool VideoEncoderAom::createImage(const QSize& size)
{
    static const unsigned int kAlignment = 32;

    const aom_img_fmt_t format = (quality_ == kMaxQuality) ? AOM_IMG_FMT_I444 : AOM_IMG_FMT_I420;

    image_.reset(aom_img_alloc(nullptr, format, static_cast<unsigned int>(size.width()),
                               static_cast<unsigned int>(size.height()), kAlignment));
    if (!image_)
    {
        LOG(ERROR) << "aom_img_alloc failed";
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderAom::createActiveMap(const QSize& size)
{
    active_map_.cols = static_cast<unsigned int>((size.width() + kMacroBlockSize - 1) / kMacroBlockSize);
    active_map_.rows = static_cast<unsigned int>((size.height() + kMacroBlockSize - 1) / kMacroBlockSize);

    active_map_buffer_.resize(active_map_.cols * active_map_.rows);
    active_map_.active_map = reinterpret_cast<quint8*>(active_map_buffer_.data());

    clearActiveMap();
}

//--------------------------------------------------------------------------------------------------
bool VideoEncoderAom::createCodec(const QSize& size)
{
    static const int kSpeed = 11;
    static const unsigned int kMainProfile = 0;
    static const unsigned int kHighProfile = 1;

    codec_.reset();

    aom_codec_iface_t* algo = aom_codec_av1_cx();

    aom_codec_err_t ret = aom_codec_enc_config_default(algo, &config_, AOM_USAGE_REALTIME);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_enc_config_default failed:" << aom_codec_err_to_string(ret);
        return false;
    }

    const int thread_count = threadCount(size);

    config_.g_profile = (image_->fmt == AOM_IMG_FMT_I444) ? kHighProfile : kMainProfile;
    config_.g_w = static_cast<unsigned int>(size.width());
    config_.g_h = static_cast<unsigned int>(size.height());
    config_.g_threads = static_cast<unsigned int>(thread_count);
    config_.g_timebase.num = 1;
    config_.g_timebase.den = 1000;
    config_.kf_mode = AOM_KF_DISABLED;
    config_.rc_min_quantizer = min_quantizer_;
    config_.rc_max_quantizer = max_quantizer_;
    config_.rc_target_bitrate = target_bitrate_kbps_;

    LOG(INFO) << "AV1 Init (size=" << size << "thread_count=" << thread_count << ")";

    // If there is an error, aom_codec_enc_init() releases the context.
    std::unique_ptr<aom_codec_ctx_t> codec = std::make_unique<aom_codec_ctx_t>();

    ret = aom_codec_enc_init(codec.get(), algo, &config_, 0);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_enc_init failed:" << aom_codec_err_to_string(ret);
        return false;
    }

    codec_.reset(codec.release());

    const int log2_threads = std::bit_width(static_cast<quint32>(thread_count)) - 1;
    int log2_columns = (log2_threads + 1) / 2;
    int log2_rows = log2_threads - log2_columns;

    // On a 1080p screen, 2 tiles use less CPU time and less bandwidth than 4 tiles.
    const int max_side = std::max(size.width(), size.height());
    if (max_side >= 1920 && max_side < 2560)
        log2_rows = 0;

    if (size.height() > size.width())
        std::swap(log2_columns, log2_rows);

    return setControl(codec_.get(), AOME_SET_CPUUSED, kSpeed) &&
           setControl(codec_.get(), AV1E_SET_TUNE_CONTENT, AOM_CONTENT_SCREEN) &&
           setControl(codec_.get(), AV1E_SET_ENABLE_INTRABC, 1) &&
           setControl(codec_.get(), AV1E_SET_CDF_UPDATE_MODE, 2) &&
           setControl(codec_.get(), AV1E_SET_TILE_COLUMNS, log2_columns) &&
           setControl(codec_.get(), AV1E_SET_TILE_ROWS, log2_rows);
}

//--------------------------------------------------------------------------------------------------
bool VideoEncoderAom::prepareImageAndActiveMap(
    bool is_key_frame, const Frame* frame, proto::video::Packet* packet, bool* is_scrolled)
{
    const QRect image_rect(QPoint(0, 0), last_size_);
    Region updated_region;

    if (!is_key_frame)
    {
        // The deblocking filter changes a maximum of 6 pixels on each side of a block edge.
        static const int kPadding = 8;

        for (const auto& rect : frame->constUpdatedRegion())
        {
            // One chroma sample of I420 is for 2x2 pixels.
            updated_region += QRect(QPoint((rect.left() - kPadding) & ~1, (rect.top() - kPadding) & ~1),
                                    QPoint((rect.right() + kPadding) | 1, (rect.bottom() + kPadding) | 1));
        }

        updated_region.intersect(image_rect);
    }
    else
    {
        updated_region = image_rect;
    }

    const qint64 image_area = static_cast<qint64>(image_rect.width()) * image_rect.height();
    QRect scroll_rect;

    old_row_hashes_.clear();

    // Only a change after a still frame can use a new slot.
    if (!is_key_frame && (still_frames_ > 0 || is_new_slot_required_))
    {
        qint64 max_area = 0;

        for (const auto& rect : updated_region)
        {
            const qint64 area = static_cast<qint64>(rect.width()) * rect.height();
            if (area > max_area)
            {
                max_area = area;
                scroll_rect = rect;
            }
        }

        if (max_area * kBusyAreaDivisor >= image_area)
            rowHashes(*image_, scroll_rect, &old_row_hashes_);
    }

    const int y_stride = image_->stride[AOM_PLANE_Y];
    const int uv_stride = image_->stride[AOM_PLANE_U];
    quint8* y_data = image_->planes[AOM_PLANE_Y];
    quint8* u_data = image_->planes[AOM_PLANE_U];
    quint8* v_data = image_->planes[AOM_PLANE_V];
    const auto convert_argb = (image_->fmt == AOM_IMG_FMT_I444) ? libyuv::ARGBToI444 : libyuv::ARGBToI420;
    qint64 updated_area = 0;

    for (const auto& rect : updated_region)
    {
        const int y_offset = y_stride * rect.y() + rect.x();
        const int uv_offset =
            uv_stride * (rect.y() >> image_->y_chroma_shift) + (rect.x() >> image_->x_chroma_shift);
        const int width = rect.width();
        const int height = rect.height();

        convert_argb(frame->frameDataAtPos(rect.topLeft()),
                     frame->stride(),
                     y_data + y_offset, y_stride,
                     u_data + uv_offset, uv_stride,
                     v_data + uv_offset, uv_stride,
                     width,
                     height);

        updated_area += static_cast<qint64>(width) * height;
    }

    if (!old_row_hashes_.empty())
        *is_scrolled = isScrolled(*image_, scroll_rect, old_row_hashes_, &row_matches_);

    const bool is_top_off_frame = is_key_frame || updated_area * kBusyAreaDivisor < image_area;

    // Small changes do not clear the count, because some screens always have small changes.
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
bool VideoEncoderAom::updateReferences(
    bool is_key_frame, bool is_top_off_frame, bool is_scrolled, const Frame* frame)
{
    static const size_t kLastReference = 0;
    static const size_t kGoldenReference = 3;
    static const size_t kMinMatchDivisor = 4;
    static const size_t kMinChangeDivisor = 50;

    const QRect image_rect(QPoint(0, 0), last_size_);

    if (is_key_frame)
    {
        reference_slots_.fill(ReferenceSlot());
        reference_slots_[0].block_hashes.resize(active_map_.cols * active_map_.rows);
        last_slot_ = 0;
    }

    std::vector<quint32>& hashes = new_block_hashes_;
    std::vector<size_t>& changed_blocks = changed_blocks_;

    hashes = reference_slots_[last_slot_].block_hashes;
    changed_blocks.clear();

    for (const auto& rect : is_key_frame ? Region(image_rect) : frame->constUpdatedRegion().intersected(image_rect))
    {
        for (int row = rect.top() / kMacroBlockSize; row <= rect.bottom() / kMacroBlockSize; ++row)
        {
            for (int column = rect.left() / kMacroBlockSize; column <= rect.right() / kMacroBlockSize; ++column)
            {
                const size_t block = static_cast<size_t>(row) * active_map_.cols + static_cast<size_t>(column);
                const quint32 hash = blockHash(*image_, column, row);

                if (hashes[block] != hash)
                {
                    hashes[block] = hash;
                    changed_blocks.emplace_back(block);
                }
            }
        }
    }

    if (is_key_frame)
    {
        reference_slots_[0].block_hashes.swap(hashes);
        return true;
    }

    size_t golden_slot = last_slot_;
    size_t new_slot = last_slot_;
    bool is_known_screen = false;

    if (!is_top_off_frame)
    {
        size_t max_matches = changed_blocks.size() / kMinMatchDivisor;

        for (size_t i = 0; i < reference_slots_.size(); ++i)
        {
            const std::vector<quint32>& slot_hashes = reference_slots_[i].block_hashes;
            if (slot_hashes.empty())
                continue;

            const size_t matches = static_cast<size_t>(std::count_if(changed_blocks.cbegin(), changed_blocks.cend(),
                [&](size_t block) { return slot_hashes[block] == hashes[block]; }));
            if (matches > max_matches)
            {
                max_matches = matches;
                golden_slot = i;
            }
        }

        reference_slots_[golden_slot].last_use = pts_;
        reference_slots_[last_slot_].last_use = pts_;

        if (golden_slot != last_slot_)
        {
            const std::vector<quint32>& golden_hashes = reference_slots_[golden_slot].block_hashes;
            size_t different_blocks = 0;

            for (size_t i = 0; i < hashes.size(); ++i)
            {
                if (hashes[i] != golden_hashes[i])
                    ++different_blocks;
            }

            is_known_screen = different_blocks * kBusyAreaDivisor < hashes.size();
        }

        if (still_frames_ > 0)
            is_new_slot_required_ = true;

        // The slot keeps the picture, because the user can show the same picture again.
        if (is_new_slot_required_ && changed_blocks.size() * kMinChangeDivisor >= hashes.size())
        {
            if (is_known_screen)
            {
                new_slot = golden_slot;
            }
            else
            {
                // The empty slots are first, then the scroll positions, then the other screens. A
                // scroll does not replace the other screens, because a scroll can fill all the
                // slots.
                std::pair<int, qint64> min_priority(is_scrolled ? 2 : 3, -1);

                for (size_t i = 0; i < reference_slots_.size(); ++i)
                {
                    const ReferenceSlot& slot = reference_slots_[i];
                    const int type = slot.block_hashes.empty() ? 0 : (slot.is_scroll_position ? 1 : 2);
                    const std::pair<int, qint64> priority(type, slot.last_use);

                    if (i != last_slot_ && priority < min_priority)
                    {
                        min_priority = priority;
                        new_slot = i;
                    }
                }
            }

            if (new_slot != last_slot_)
                reference_slots_[last_slot_].is_scroll_position = is_scrolled;

            is_new_slot_required_ = false;
        }
    }

    aom_svc_ref_frame_config_t config;
    memset(&config, 0, sizeof(config));

    std::fill(std::begin(config.ref_idx), std::end(config.ref_idx), static_cast<int>(last_slot_));
    config.reference[kLastReference] = 1;
    config.refresh[new_slot] = 1;

    if (golden_slot != last_slot_)
    {
        config.reference[kGoldenReference] = 1;
        config.ref_idx[kGoldenReference] = static_cast<int>(golden_slot);

        if (is_known_screen && golden_slot != new_slot)
            reference_slots_[golden_slot] = ReferenceSlot();
    }

    reference_slots_[new_slot].block_hashes.swap(hashes);
    reference_slots_[new_slot].is_scroll_position = false;
    last_slot_ = new_slot;

    aom_codec_err_t ret = aom_codec_control(codec_.get(), AV1E_SET_SVC_REF_FRAME_CONFIG, &config);
    if (ret != AOM_CODEC_OK)
    {
        LOG(ERROR) << "aom_codec_control(AV1E_SET_SVC_REF_FRAME_CONFIG) failed:" << aom_codec_err_to_string(ret);
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderAom::updateConfig(bool is_key_frame, bool is_top_off_frame, const Frame* frame,
                                   const proto::video::Packet& packet)
{
    static const quint32 kTopOffStep = 10;
    static const quint32 kMotionStep = 8;

    // Small changes do not have sufficient work for more threads.
    static const qint64 kSmallArea = 640 * 360;
    static const int kSmallAreaThreads = 2;

    const bool was_still = still_frames_ * frame_duration_ms_ >= kStillTimeMs;
    const bool was_motion = still_frames_ == 0;
    still_frames_ = is_top_off_frame ? still_frames_ + 1 : 0;
    const bool is_still = still_frames_ * frame_duration_ms_ >= kStillTimeMs;

    quint32 min_quantizer = min_quantizer_;
    quint32 max_quantizer = max_quantizer_;

    if (!is_top_off_frame && was_still)
    {
        // The codec does not find a change that is on less than half of the picture. Thus the codec
        // keeps the small quantizer of the still screen, and the frame is too large for the
        // bandwidth.
        min_quantizer = max_quantizer_;
    }
    else if (!is_top_off_frame && was_motion)
    {
        // The rate control decreases the quantizer to the minimum when the bandwidth is sufficient.
        // A small quantizer uses more CPU time and more bandwidth. Thus the minimum is larger
        // during continuous motion, and the top-off makes the picture clear after the motion.
        min_quantizer = std::min(min_quantizer_ + kMotionStep, max_quantizer_);
    }
    else if (is_still && !is_key_frame && isTopOffRequired() && frame->constUpdatedRegion().isEmpty())
    {
        // The top-off of a small change is one frame, because this frame is also small.
        min_quantizer = is_last_change_small_ ?
            min_quantizer_ : std::max(top_off_quantizer_, min_quantizer_ + kTopOffStep) - kTopOffStep;
        max_quantizer = min_quantizer;
    }

    qint64 active_area = 0;
    for (const auto& rect : packet.dirty_rect())
        active_area += static_cast<qint64>(rect.width()) * rect.height();

    int thread_count = threadCount(last_size_);
    if (active_area < kSmallArea)
        thread_count = std::min(thread_count, kSmallAreaThreads);

    if (config_.rc_min_quantizer == min_quantizer && config_.rc_max_quantizer == max_quantizer &&
        config_.g_threads == static_cast<unsigned int>(thread_count))
    {
        return;
    }

    config_.rc_min_quantizer = min_quantizer;
    config_.rc_max_quantizer = max_quantizer;
    config_.g_threads = static_cast<unsigned int>(thread_count);

    aom_codec_err_t ret = aom_codec_enc_config_set(codec_.get(), &config_);
    if (ret != AOM_CODEC_OK)
        LOG(ERROR) << "aom_codec_enc_config_set failed:" << aom_codec_err_to_string(ret);
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderAom::checkTopOff(quint32 quantizer, bool is_key_frame)
{
    if (quantizer <= min_quantizer_)
    {
        top_off_region_.clear();
        return;
    }

    // A key frame is not counted, because the quantizer of the subsequent frames is larger.
    if (is_key_frame)
        return;

    const qint64 stalled_frames_limit = 1000 / frame_duration_ms_;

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
void VideoEncoderAom::addRectToActiveMap(const QRect& rect)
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
void VideoEncoderAom::clearActiveMap()
{
    memset(active_map_buffer_.data(), 0, active_map_buffer_.size());
}

//--------------------------------------------------------------------------------------------------
void VideoEncoderAom::ImageDeleter::operator()(aom_image_t* image) const
{
    aom_img_free(image);
}
