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

#include "base/linux/x11_util.h"

#include <unistd.h>

#include "base/logging.h"
#include "base/linux/x11_headers.h"
#include "proto/desktop_input.h"

namespace {

//--------------------------------------------------------------------------------------------------
int onIoError(Display* /* display */)
{
    LOG(INFO) << "X11 connection lost (session ended or switched); exiting";
    _exit(0);
    return 0;
}

} // namespace

//--------------------------------------------------------------------------------------------------
// static
void X11Util::exitOnConnectionLoss()
{
    XSetIOErrorHandler(onIoError);
}

//--------------------------------------------------------------------------------------------------
// static
quint32 X11Util::lockKeyFlags()
{
    Display* display = XOpenDisplay(nullptr);
    if (!display)
    {
        LOG(ERROR) << "XOpenDisplay failed";
        return 0;
    }

    unsigned int state = 0;
    XkbGetIndicatorState(display, XkbUseCoreKbd, &state);
    XCloseDisplay(display);

    quint32 flags = 0;
    if (state & 1)
        flags |= proto::input::KeyEvent::CAPSLOCK;
    if (state & 2)
        flags |= proto::input::KeyEvent::NUMLOCK;
    return flags;
}
