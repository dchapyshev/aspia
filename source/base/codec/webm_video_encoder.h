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

#ifndef BASE_CODEC_WEBM_VIDEO_ENCODER_H
#define BASE_CODEC_WEBM_VIDEO_ENCODER_H

#include <QSize>

#include "base/codec/scoped_aom_codec.h"
#include "base/codec/video_decoder.h"

namespace proto::video {
class Packet;
} // namespace proto::video

class WebmVideoEncoder
{
public:
    WebmVideoEncoder();
    ~WebmVideoEncoder();

    bool encode(const VideoDecoder::YuvView& frame, proto::video::Packet* packet);

private:
    bool createCodec();

    QSize last_frame_size_;
    qint64 pts_ = 0;
    ScopedAomCodec codec_;

    Q_DISABLE_COPY_MOVE(WebmVideoEncoder)
};

#endif // BASE_CODEC_WEBM_VIDEO_ENCODER_H
