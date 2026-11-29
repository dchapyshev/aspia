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

#ifndef COMMON_KEYCODE_CONVERTER_H
#define COMMON_KEYCODE_CONVERTER_H

#include <QString>

class QKeyEvent;

// This structure is used to define the keycode mapping table.
// It is defined here because the unittests need access to it.
typedef struct
{
    // USB keycode:
    //  Upper 16-bits: USB Usage Page.
    //  Lower 16-bits: USB Usage Id: Assigned ID within this usage page.
    quint32 usb_keycode;

    // Contains one of the following:
    //  On Linux: XKB scancode
    //  On Windows: Windows OEM scancode
    //  On Mac: Mac keycode
    int native_keycode;

    int qt_keycode;
} KeycodeMapEntry;

class KeycodeConverter
{
public:
    static constexpr quint32 kUsbLeftCtrl   = 0x0700e0;
    static constexpr quint32 kUsbLeftShift  = 0x0700e1;
    static constexpr quint32 kUsbLeftAlt    = 0x0700e2;
    static constexpr quint32 kUsbLeftMeta   = 0x0700e3;
    static constexpr quint32 kUsbRightCtrl  = 0x0700e4;
    static constexpr quint32 kUsbRightShift = 0x0700e5;
    static constexpr quint32 kUsbRightAlt   = 0x0700e6;
    static constexpr quint32 kUsbRightMeta  = 0x0700e7;

    static constexpr quint32 kUsbEscape   = 0x070029;
    static constexpr quint32 kUsbTab      = 0x07002b;
    static constexpr quint32 kUsbHome     = 0x07004a;
    static constexpr quint32 kUsbPageUp   = 0x07004b;
    static constexpr quint32 kUsbDelete   = 0x07004c;
    static constexpr quint32 kUsbEnd      = 0x07004d;
    static constexpr quint32 kUsbPageDown = 0x07004e;
    static constexpr quint32 kUsbRight    = 0x07004f;
    static constexpr quint32 kUsbLeft     = 0x070050;
    static constexpr quint32 kUsbDown     = 0x070051;
    static constexpr quint32 kUsbUp       = 0x070052;

    // Return the value that identifies an invalid native keycode.
    static int invalidNativeKeycode();

    // Return the value that identifies an invalid USB keycode.
    static quint32 invalidUsbKeycode();

    // Return the value that identifies an invalid Qt keycode.
    static int invalidQtKeycode();

    // Convert a USB keycode into an equivalent platform native keycode.
    static int usbKeycodeToNativeKeycode(quint32 usb_keycode);

    // Convert a platform native keycode into an equivalent USB keycode.
    static quint32 nativeKeycodeToUsbKeycode(int native_keycode);

    // Convert a Qt keycode into an equivalent USB keycode.
    static quint32 qtKeycodeToUsbKeycode(int qt_keycode);

    // Return the printable characters typed by a key press, or an empty string for a shortcut.
    static QString printableText(const QKeyEvent* event);

private:
    Q_DISABLE_COPY_MOVE(KeycodeConverter)
};

#endif // COMMON_KEYCODE_CONVERTER_H
