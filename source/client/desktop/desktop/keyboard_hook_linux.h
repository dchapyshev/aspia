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

#ifndef CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_LINUX_H
#define CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_LINUX_H

#include "client/desktop/desktop/keyboard_hook.h"

#include <QPointer>

class QWindow;

class KeyboardHookLinux final : public KeyboardHook
{
public:
    explicit KeyboardHookLinux(QWidget* widget);
    ~KeyboardHookLinux() final;

    // KeyboardHook implementation.
    void setEnabled(bool enable) final;

private:
    QWidget* widget_ = nullptr;
    QPointer<QWindow> grab_window_;

    Q_DISABLE_COPY_MOVE(KeyboardHookLinux)
};

#endif // CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_LINUX_H
