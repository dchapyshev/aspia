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

#ifndef CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_MAC_H
#define CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_MAC_H

#include "client/desktop/desktop/keyboard_hook.h"

#include <QSet>

#include "base/mac/scoped_cftyperef.h"

#include <CoreGraphics/CGEventTypes.h>

class KeyboardHookMac final : public KeyboardHook
{
public:
    explicit KeyboardHookMac(QWidget* widget);
    ~KeyboardHookMac() final;

    // KeyboardHook implementation.
    void setEnabled(bool enable) final;

private:
    static CGEventRef keyboardFilterProc(
        CGEventTapProxy proxy, CGEventType type, CGEventRef event, void* user_info);
    bool interceptKey(CGEventType type, CGEventRef event);

    ScopedCFTypeRef<CFMachPortRef> event_tap_;
    ScopedCFTypeRef<CFRunLoopSourceRef> event_tap_source_;
    QSet<quint32> intercepted_keys_;

    Q_DISABLE_COPY_MOVE(KeyboardHookMac)
};

#endif // CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_MAC_H
