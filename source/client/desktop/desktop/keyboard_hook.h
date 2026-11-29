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

#ifndef CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_H
#define CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_H

#include <QObject>

class QWidget;

class KeyboardHook : public QObject
{
    Q_OBJECT

public:
    explicit KeyboardHook(QWidget* widget);
    virtual ~KeyboardHook() = default;

    static KeyboardHook* create(QWidget* widget);

    virtual void setEnabled(bool enable) = 0;

signals:
    void sig_keyEvent(quint32 usb_keycode, bool pressed, const QList<quint32>& modifiers);
};

#endif // CLIENT_DESKTOP_DESKTOP_KEYBOARD_HOOK_H
