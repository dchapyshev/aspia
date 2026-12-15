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

package org.aspia.client;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;
import android.view.KeyEvent;

import org.qtproject.qt.android.bindings.QtActivity;

// Disables Qt's in-app accessibility bridge before Qt starts. When any device-wide accessibility service
// is enabled (e.g. the Aspia host's input service, or a screen reader), Qt would otherwise activate its
// own accessibility bridge, which deadlocks with the OpenGL window surface and aborts on start
// (QtAndroidAccessibility vs QAndroidPlatformOpenGLWindow::eglSurface). Qt checks this environment
// variable in QtAccessibilityDelegate on the Java side, so it must be set before the base onCreate()
// runs the Qt setup.
public final class ClientActivity extends QtActivity
{
    private static final int REQUEST_CODE_NOTIFICATIONS = 0x4153;

    @Override
    public void onCreate(Bundle savedInstanceState)
    {
        try
        {
            Os.setenv("QT_ANDROID_DISABLE_ACCESSIBILITY", "1", true);
        }
        catch (ErrnoException e)
        {
            // Ignore: accessibility just stays enabled.
        }

        super.onCreate(savedInstanceState);
    }

    // In landscape a phone keyboard goes fullscreen and sends its Shift to the application as key
    // events. Qt restarts the input on every key event in that mode, and the restart drops the Shift
    // the keyboard has just set, so the letter case never switches. The case of a letter comes with
    // the letter itself, so the modifier keys of the on-screen keyboard are not passed to Qt.
    @Override
    public boolean dispatchKeyEvent(KeyEvent event)
    {
        if ((event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) != 0 &&
            KeyEvent.isModifierKey(event.getKeyCode()))
        {
            return true;
        }

        return super.dispatchKeyEvent(event);
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults)
    {
        // Qt knows only the requests it has made itself.
        if (requestCode == REQUEST_CODE_NOTIFICATIONS)
            return;

        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
    }

    // Without the permission Android does not show the notification of an active session. After two
    // refusals Android stops asking the user on its own.
    public static void requestNotificationPermission(Activity activity)
    {
        if (activity.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) ==
            PackageManager.PERMISSION_GRANTED)
        {
            return;
        }

        activity.requestPermissions(
            new String[] { Manifest.permission.POST_NOTIFICATIONS }, REQUEST_CODE_NOTIFICATIONS);
    }

    public static void restart(Activity activity)
    {
        activity.startActivity(Intent.makeRestartActivityTask(activity.getComponentName()));
        Process.killProcess(Process.myPid());
    }
}
