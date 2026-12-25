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

#include "client/yuv_converter.h"

#include <libyuv/convert_argb.h>
#include <libyuv/planar_functions.h>

#include "base/desktop/frame.h"
#include "base/desktop/frame_aligned.h"

namespace {

// Row alignment of the ARGB output buffer, matching the value used elsewhere in the pipeline.
const size_t kArgbAlignment = 32;

} // namespace

//--------------------------------------------------------------------------------------------------
YuvConverter::YuvConverter() = default;

//--------------------------------------------------------------------------------------------------
YuvConverter::~YuvConverter() = default;

//--------------------------------------------------------------------------------------------------
YuvConverter::Result YuvConverter::convert(
    const VideoDecoder::YuvView& src, const QList<QRect>& dirty_rects)
{
    if (!src.isValid())
        return Result::FAILED;

    Result result = Result::LAST_FRAME;

    if (!frame_.isValid() || frame_.size() != src.size())
    {
        std::unique_ptr<FrameAligned> aligned = FrameAligned::create(src.size(), kArgbAlignment);
        if (!aligned)
            return Result::FAILED;
        frame_ = SharedFrame(std::move(aligned));
        result = Result::NEW_FRAME;
    }

    // The GUI thread paints this same buffer; the write access holds the lock while converting so a
    // paint never sees a half-written frame.
    const SharedFrame::WriteAccess access = frame_.write();
    Frame& dst = access.get();

    const QRect frame_rect(QPoint(0, 0), src.size());

    for (const QRect& rect : dirty_rects)
    {
        const QRect clipped = rect.intersected(frame_rect);
        if (clipped.isEmpty())
            continue;

        if (src.format() == VideoDecoder::YuvView::Format::GBR444)
        {
            // Merge straight to the display's B,G,R,A byte order, with opaque alpha.
            const int x = clipped.x();
            const int y = clipped.y();
            libyuv::MergeARGBPlane(src.planeDataAt(2, x, y), src.planeStride(2),
                                   src.planeDataAt(0, x, y), src.planeStride(0),
                                   src.planeDataAt(1, x, y), src.planeStride(1),
                                   nullptr, 0, dst.frameDataAtPos(x, y), dst.stride(),
                                   clipped.width(), clipped.height());
            continue;
        }

        // I420ToARGB shares a chroma sample across each 2x2 block from its origin.
        // Convert any leading odd row/column separately to keep the chroma grid aligned.
        for (int y = clipped.top(), h; y <= clipped.bottom(); y += h)
        {
            h = y % 2 ? 1 : clipped.bottom() - y + 1;
            for (int x = clipped.left(), w; x <= clipped.right(); x += w)
            {
                w = x % 2 ? 1 : clipped.right() - x + 1;
                if (libyuv::I420ToARGB(src.planeDataAt(0, x, y), src.planeStride(0),
                                       src.planeDataAt(1, x, y), src.planeStride(1),
                                       src.planeDataAt(2, x, y), src.planeStride(2),
                                       dst.frameDataAtPos(x, y), dst.stride(), w, h) != 0)
                {
                    return Result::FAILED;
                }
            }
        }
    }

    return result;
}
