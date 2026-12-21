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

#ifndef BASE_LINUX_X11_UTIL_H
#define BASE_LINUX_X11_UTIL_H

#include <QtGlobal>

class X11Util
{
public:
    // After this call, the process stops immediately when a connection to the X server is lost.
    // The exit code is 0. This applies to all the connections of the process.
    static void exitOnConnectionLoss();

    // Returns the flags of proto::input::KeyEvent for the Caps Lock and Num Lock keys that are on.
    static quint32 lockKeyFlags();

private:
    Q_DISABLE_COPY_MOVE(X11Util)
};

#endif // BASE_LINUX_X11_UTIL_H
