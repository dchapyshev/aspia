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

#ifndef COMMON_DESKTOP_SESSION_CONSTANTS_H
#define COMMON_DESKTOP_SESSION_CONSTANTS_H

#include <QtTypes>

extern const char kFlagVideoVP8[];
extern const char kFlagVideoVP9[];
extern const char kFlagVideoAV1[];
extern const char kFlagAdvancedVideoQuality[];
extern const char kFlagAudioOpus[];
extern const char kFlagOSWindows[];
extern const char kFlagOSMacOS[];
extern const char kFlagOSLinux[];
extern const char kFlagOSAndroid[];
extern const char kFlagPasteAsKeystrokes[];
extern const char kFlagClipboard[];
extern const char kFlagCursorShape[];
extern const char kFlagCursorPosition[];
extern const char kFlagDesktopEffects[];
extern const char kFlagDesktopWallpaper[];
extern const char kFlagLockAtDisconnect[];
extern const char kFlagBlockInput[];
extern const char kFlagPowerControl[];
extern const char kFlagSelectScreen[];
extern const char kFlagTaskManager[];
extern const char kFlagFileClipboard[];
extern const char kFlagPortable[];
extern const char kFlagElevated[];

// The longest text of a text input event, in characters.
[[maybe_unused]] constexpr qsizetype kMaxTextEventLength = 128;

enum class HostOs
{
    UNKNOWN,
    WINDOWS,
    MACOS,
    LINUX,
    ANDROID_OS
};

#endif // COMMON_DESKTOP_SESSION_CONSTANTS_H
