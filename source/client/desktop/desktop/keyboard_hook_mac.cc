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

#include "client/desktop/desktop/keyboard_hook_mac.h"

#include <Carbon/Carbon.h>
#include <IOKit/hidsystem/IOLLEvent.h>

#include "base/logging.h"
#include "common/keycode_converter.h"

//--------------------------------------------------------------------------------------------------
KeyboardHookMac::KeyboardHookMac(QWidget* widget)
    : KeyboardHook(widget)
{
    LOG(TRACE) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
KeyboardHookMac::~KeyboardHookMac()
{
    LOG(TRACE) << "Dtor";
    setEnabled(false);
}

//--------------------------------------------------------------------------------------------------
void KeyboardHookMac::setEnabled(bool enable)
{
    if (enable == static_cast<bool>(event_tap_))
        return;

    if (enable)
    {
        const CGEventMask keyboard_mask =
            CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged);

        event_tap_ = CGEventTapCreate(kCGHIDEventTap,
                                      kCGHeadInsertEventTap,
                                      kCGEventTapOptionDefault,
                                      keyboard_mask,
                                      keyboardFilterProc,
                                      this);
        if (!event_tap_)
        {
            LOG(ERROR) << "CGEventTapCreate failed";
            return;
        }

        event_tap_source_ =
            CFMachPortCreateRunLoopSource(kCFAllocatorDefault, event_tap_.get(), 0);
        if (!event_tap_source_)
        {
            LOG(ERROR) << "CFMachPortCreateRunLoopSource failed";
            event_tap_.reset(nullptr);
            return;
        }

        CFRunLoopAddSource(CFRunLoopGetCurrent(), event_tap_source_.get(), kCFRunLoopCommonModes);
        CGEventTapEnable(event_tap_.get(), true);
        LOG(INFO) << "Keyboard event tap installed";
    }
    else
    {
        CGEventTapEnable(event_tap_.get(), false);
        CFRunLoopRemoveSource(CFRunLoopGetCurrent(), event_tap_source_.get(), kCFRunLoopCommonModes);
        event_tap_source_.reset(nullptr);
        event_tap_.reset(nullptr);
        intercepted_keys_.clear();
        LOG(INFO) << "Keyboard event tap removed";
    }
}

//--------------------------------------------------------------------------------------------------
// static
CGEventRef KeyboardHookMac::keyboardFilterProc(
    CGEventTapProxy /* proxy */, CGEventType type, CGEventRef event, void* user_info)
{
    KeyboardHookMac* self = reinterpret_cast<KeyboardHookMac*>(user_info);

    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput)
    {
        LOG(INFO) << "Keyboard event tap is disabled by the system (type:" << type << "), enabling it again";
        CGEventTapEnable(self->event_tap_.get(), true);
        return event;
    }

    if (self->interceptKey(type, event))
        return nullptr;

    return event;
}

//--------------------------------------------------------------------------------------------------
bool KeyboardHookMac::interceptKey(CGEventType type, CGEventRef event)
{
    const CGKeyCode key_code =
        static_cast<CGKeyCode>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
    const CGEventFlags event_flags = CGEventGetFlags(event);

    quint32 usb_keycode = KeycodeConverter::invalidUsbKeycode();
    bool pressed = false;

    if (type == kCGEventFlagsChanged)
    {
        switch (key_code)
        {
            case kVK_Command:
                usb_keycode = KeycodeConverter::kUsbLeftCtrl;
                pressed = (event_flags & NX_DEVICELCMDKEYMASK) != 0;
                break;
            case kVK_RightCommand:
                usb_keycode = KeycodeConverter::kUsbRightCtrl;
                pressed = (event_flags & NX_DEVICERCMDKEYMASK) != 0;
                break;
            case kVK_Control:
                usb_keycode = KeycodeConverter::kUsbLeftMeta;
                pressed = (event_flags & NX_DEVICELCTLKEYMASK) != 0;
                break;
            case kVK_RightControl:
                usb_keycode = KeycodeConverter::kUsbRightMeta;
                pressed = (event_flags & NX_DEVICERCTLKEYMASK) != 0;
                break;
            default:
                return false;
        }
    }
    else
    {
        usb_keycode = KeycodeConverter::nativeKeycodeToUsbKeycode(static_cast<int>(key_code));
        if (usb_keycode == KeycodeConverter::invalidUsbKeycode())
        {
            LOG(ERROR) << "Unable to convert key code:" << key_code;
            return false;
        }

        pressed = (type == kCGEventKeyDown);
    }

    QList<quint32> modifiers;

    if (!intercepted_keys_.contains(usb_keycode))
    {
        if (!pressed)
            return false;

        const bool system_modifier_pressed =
            intercepted_keys_.contains(KeycodeConverter::kUsbLeftCtrl) ||
            intercepted_keys_.contains(KeycodeConverter::kUsbRightCtrl) ||
            intercepted_keys_.contains(KeycodeConverter::kUsbLeftMeta) ||
            intercepted_keys_.contains(KeycodeConverter::kUsbRightMeta);
        if (type != kCGEventFlagsChanged && !system_modifier_pressed)
            return false;

        if (event_flags & kCGEventFlagMaskShift)
            modifiers.emplace_back(KeycodeConverter::kUsbLeftShift);

        if (event_flags & kCGEventFlagMaskAlternate)
            modifiers.emplace_back(KeycodeConverter::kUsbLeftAlt);

        intercepted_keys_.insert(usb_keycode);
    }
    else if (!pressed)
    {
        intercepted_keys_.remove(usb_keycode);
    }

    emit sig_keyEvent(usb_keycode, pressed, modifiers);
    return true;
}
