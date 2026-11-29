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

#include "client/desktop/desktop/keyboard_hook_win.h"

#include <QWidget>

#include "base/logging.h"
#include "common/keycode_converter.h"

namespace {

KeyboardHookWin* g_active_hook = nullptr;

} // namespace

//--------------------------------------------------------------------------------------------------
KeyboardHookWin::KeyboardHookWin(QWidget* widget)
    : KeyboardHook(widget),
      widget_(widget)
{
    LOG(TRACE) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
KeyboardHookWin::~KeyboardHookWin()
{
    LOG(TRACE) << "Dtor";
    setEnabled(false);
}

//--------------------------------------------------------------------------------------------------
void KeyboardHookWin::setEnabled(bool enable)
{
    if (enable == keyboard_hook_.isValid())
        return;

    if (enable)
    {
        keyboard_hook_.reset(SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHookProc, nullptr, 0));
        if (!keyboard_hook_.isValid())
        {
            PLOG(ERROR) << "SetWindowsHookExW failed, key combinations are not intercepted";
            return;
        }

        g_active_hook = this;
        LOG(INFO) << "Keyboard hook installed";
    }
    else
    {
        keyboard_hook_.reset();
        intercepted_keys_.clear();

        if (g_active_hook == this)
            g_active_hook = nullptr;

        LOG(INFO) << "Keyboard hook removed";
    }
}

//--------------------------------------------------------------------------------------------------
// static
LRESULT CALLBACK KeyboardHookWin::keyboardHookProc(INT code, WPARAM wparam, LPARAM lparam)
{
    KeyboardHookWin* self = g_active_hook;
    if (code != HC_ACTION || !self)
        return CallNextHookEx(nullptr, code, wparam, lparam);

    KBDLLHOOKSTRUCT* hook = reinterpret_cast<KBDLLHOOKSTRUCT*>(lparam);
    if (hook->vkCode == VK_CAPITAL || hook->vkCode == VK_NUMLOCK)
        return CallNextHookEx(nullptr, code, wparam, lparam);

    const quint32 scan_code = hook->scanCode | ((hook->flags & LLKHF_EXTENDED) ? 0x100 : 0);

    const quint32 usb_keycode = KeycodeConverter::nativeKeycodeToUsbKeycode(static_cast<int>(scan_code));
    if (usb_keycode == KeycodeConverter::invalidUsbKeycode())
        return CallNextHookEx(nullptr, code, wparam, lparam);

    const bool is_foreground =
        self->widget_->window()->winId() == reinterpret_cast<WId>(GetForegroundWindow());
    const bool is_pressed = (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN);

    if (is_foreground && self->interceptKey(*hook, usb_keycode, is_pressed))
        return TRUE;

    return CallNextHookEx(nullptr, code, wparam, lparam);
}

//--------------------------------------------------------------------------------------------------
bool KeyboardHookWin::interceptKey(const KBDLLHOOKSTRUCT& hook, quint32 usb_keycode, bool pressed)
{
    QList<quint32> modifiers;

    if (!intercepted_keys_.contains(usb_keycode))
    {
        if (!pressed || (GetAsyncKeyState(hook.vkCode) & 0x8000))
            return false;

        static const struct
        {
            int vk;
            quint32 usb_keycode;
        } kModifiers[] =
        {
            { VK_LCONTROL, KeycodeConverter::kUsbLeftCtrl },
            { VK_RCONTROL, KeycodeConverter::kUsbRightCtrl },
            { VK_LSHIFT, KeycodeConverter::kUsbLeftShift },
            { VK_RSHIFT, KeycodeConverter::kUsbRightShift },
            { VK_LMENU, KeycodeConverter::kUsbLeftAlt },
            { VK_RMENU, KeycodeConverter::kUsbRightAlt }
        };

        for (const auto& modifier : kModifiers)
        {
            if (GetAsyncKeyState(modifier.vk) & 0x8000)
                modifiers.emplace_back(modifier.usb_keycode);
        }

        intercepted_keys_.insert(usb_keycode);
    }
    else if (!pressed)
    {
        intercepted_keys_.remove(usb_keycode);
    }

    emit sig_keyEvent(usb_keycode, pressed, modifiers);
    return true;
}
