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

#include "client/desktop/desktop/keyboard_hook_linux.h"

#include <QWidget>
#include <QWindow>
#include <QtGui/qguiapplication_platform.h>

#include <xcb/xcb.h>

#include "base/logging.h"

namespace {

//--------------------------------------------------------------------------------------------------
// Mutter passes a keyboard grab of an Xwayland window to the compositor only if the window asked for
// it with this message. A plain X server ignores the message.
void allowXwaylandGrab(WId window)
{
    auto* x11_app = qApp->nativeInterface<QNativeInterface::QX11Application>();
    if (!x11_app)
        return;

    xcb_connection_t* connection = x11_app->connection();
    if (!connection)
        return;

    static const char kAtomName[] = "_XWAYLAND_MAY_GRAB_KEYBOARD";

    xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(connection,
        xcb_intern_atom(connection, false, sizeof(kAtomName) - 1, kAtomName), nullptr);
    if (!reply)
        return;

    xcb_client_message_event_t event = {};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = static_cast<xcb_window_t>(window);
    event.type = reply->atom;
    event.data.data32[0] = 1;

    free(reply);

    xcb_screen_t* screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
    if (!screen)
        return;

    xcb_send_event(connection, false, screen->root,
                   XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT,
                   reinterpret_cast<const char*>(&event));
    xcb_flush(connection);
}

} // namespace

//--------------------------------------------------------------------------------------------------
KeyboardHookLinux::KeyboardHookLinux(QWidget* widget)
    : KeyboardHook(widget),
      widget_(widget)
{
    LOG(TRACE) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
KeyboardHookLinux::~KeyboardHookLinux()
{
    LOG(TRACE) << "Dtor";
    setEnabled(false);
}

//--------------------------------------------------------------------------------------------------
void KeyboardHookLinux::setEnabled(bool enable)
{
    if (enable == !grab_window_.isNull())
        return;

    if (enable)
    {
        QWindow* window = widget_->window()->windowHandle();
        if (!window)
            return;

        allowXwaylandGrab(window->winId());

        if (!window->setKeyboardGrabEnabled(true))
        {
            LOG(ERROR) << "Unable to grab keyboard, key combinations are not intercepted";
            return;
        }

        grab_window_ = window;
        LOG(INFO) << "Keyboard grab enabled";
    }
    else
    {
        grab_window_->setKeyboardGrabEnabled(false);
        grab_window_.clear();
        LOG(INFO) << "Keyboard grab disabled";
    }
}
