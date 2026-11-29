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

#include "client/desktop/desktop/keyboard_hook.h"

#include <QWidget>

#if defined(Q_OS_WINDOWS)
#include "client/desktop/desktop/keyboard_hook_win.h"
#elif defined(Q_OS_MACOS)
#include "client/desktop/desktop/keyboard_hook_mac.h"
#elif defined(Q_OS_LINUX)
#include "client/desktop/desktop/keyboard_hook_linux.h"
#endif

//--------------------------------------------------------------------------------------------------
KeyboardHook::KeyboardHook(QWidget* widget)
    : QObject(widget)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
// static
KeyboardHook* KeyboardHook::create(QWidget* widget)
{
#if defined(Q_OS_WINDOWS)
    return new KeyboardHookWin(widget);
#elif defined(Q_OS_MACOS)
    return new KeyboardHookMac(widget);
#elif defined(Q_OS_LINUX)
    return new KeyboardHookLinux(widget);
#else
    Q_UNUSED(widget)
    return nullptr;
#endif
}
