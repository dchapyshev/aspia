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

#ifndef BASE_CODEC_VIDEO_DECODER_DAV1D_H
#define BASE_CODEC_VIDEO_DECODER_DAV1D_H

#include "base/codec/video_decoder.h"

struct Dav1dContext;
struct Dav1dPicture;

class VideoDecoderDav1d final : public VideoDecoder
{
public:
    ~VideoDecoderDav1d() final;

    static std::unique_ptr<VideoDecoderDav1d> create();

    // VideoDecoder implementation.
    Result decode(const proto::video::Packet& packet) final;

private:
    VideoDecoderDav1d();
    bool initialize();

    Dav1dContext* context_ = nullptr;
    std::unique_ptr<Dav1dPicture> picture_;

    Q_DISABLE_COPY_MOVE(VideoDecoderDav1d)
};

#endif // BASE_CODEC_VIDEO_DECODER_DAV1D_H
