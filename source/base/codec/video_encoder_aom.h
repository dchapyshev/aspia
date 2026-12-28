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

#ifndef BASE_CODEC_VIDEO_ENCODER_AOM_H
#define BASE_CODEC_VIDEO_ENCODER_AOM_H

#include <aom/aom_encoder.h>
#include <aom/aomcx.h>

#include <array>

#include "base/codec/scoped_aom_codec.h"
#include "base/codec/video_encoder.h"
#include "base/desktop/region.h"

class VideoEncoderAom final : public VideoEncoder
{
public:
    VideoEncoderAom();
    ~VideoEncoderAom() final = default;

    // VideoEncoder implementation.
    Result encode(const Frame* frame, proto::video::Packet* packet) final;
    void setBandwidth(qint64 bandwidth) final;
    void setFrameRate(int fps) final;
    void setQuality(quint32 quality) final;
    bool isTopOffRequired() const final;

private:
    friend class VideoEncoderAomTestPeer;

    struct ImageDeleter
    {
        void operator()(aom_image_t* image) const;
    };

    struct ReferenceSlot
    {
        std::vector<quint32> block_hashes;
        qint64 last_use = -1;
        bool is_scroll_position = false;
    };

    bool createImage(const QSize& size);
    void createActiveMap(const QSize& size);
    bool createCodec(const QSize& size);
    bool prepareImageAndActiveMap(
        bool is_key_frame, const Frame* frame, proto::video::Packet* packet, bool* is_scrolled);
    bool updateReferences(bool is_key_frame, bool is_top_off_frame, bool is_scrolled, const Frame* frame);
    void updateConfig(bool is_key_frame, bool is_top_off_frame, const Frame* frame,
                      const proto::video::Packet& packet);
    void checkTopOff(quint32 quantizer, bool is_key_frame);
    void addRectToActiveMap(const QRect& rect);
    void clearActiveMap();

    QSize last_size_;
    quint32 quality_ = 0;

    quint32 min_quantizer_ = 10;
    quint32 max_quantizer_ = 30;
    quint32 target_bitrate_kbps_ = 1000;
    qint64 frame_duration_ms_ = 80;
    qint64 pts_ = 0;

    aom_codec_enc_cfg_t config_;
    ScopedAomCodec codec_;
    std::unique_ptr<aom_image_t, ImageDeleter> image_;

    QByteArray active_map_buffer_;
    aom_active_map_t active_map_;

    std::array<ReferenceSlot, 8> reference_slots_;
    size_t last_slot_ = 0;
    bool is_new_slot_required_ = false;

    std::vector<quint32> new_block_hashes_;
    std::vector<size_t> changed_blocks_;
    std::vector<quint32> old_row_hashes_;
    std::vector<int> row_matches_;

    qint64 still_frames_ = 0;

    Region top_off_region_;
    quint32 top_off_quantizer_ = 0;
    qint64 top_off_stalled_frames_ = 0;
    bool is_last_change_small_ = false;

    Q_DISABLE_COPY_MOVE(VideoEncoderAom)
};

#endif // BASE_CODEC_VIDEO_ENCODER_AOM_H
