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

#ifndef BASE_CODEC_VIDEO_QUALITY_H
#define BASE_CODEC_VIDEO_QUALITY_H

#include <QtTypes>

// Config.quality values 0..10 retain their original meaning. Higher presets are negotiated
// with the advanced video quality capability before either end uses them.
namespace VideoQuality {

inline constexpr quint32 kHigh = 10;
inline constexpr quint32 kUltra = 11;
inline constexpr quint32 kNative = 12;
inline constexpr quint32 kLossless = 13;
inline constexpr quint32 kUltraQuantizer = 4;

constexpr quint32 maxBitrateKbps(quint32 quality)
{
    return quality >= kUltra && quality <= kLossless ? 100'000 : 16'000;
}

constexpr bool isFullColor(quint32 quality)
{
    return quality == kNative || quality == kLossless;
}

constexpr bool usesNativeSize(quint32 quality)
{
    return quality >= kHigh && quality <= kLossless;
}

constexpr quint32 negotiated(quint32 quality, bool advanced)
{
    return quality <= (advanced ? kLossless : kHigh) ? quality : kHigh;
}

} // namespace VideoQuality

#endif // BASE_CODEC_VIDEO_QUALITY_H
