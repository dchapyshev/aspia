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

package org.aspia.host;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.accessibilityservice.GestureDescription;
import android.accessibilityservice.InputMethod;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.Path;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.Log;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityManager;
import android.view.inputmethod.EditorInfo;

// Accessibility service backing InputInjectorAndroid. It is bound by the system once the user enables it
// in the accessibility settings; the native side calls the static entry points to dispatch gestures and
// global actions. Gestures must be dispatched from the service instance, so all calls are posted to the
// main looper.
public final class InputService extends AccessibilityService
{
    private static final String TAG = "Aspia";

    private static volatile InputService sInstance = null;
    private static final Handler sHandler = new Handler(Looper.getMainLooper());

    @Override
    public void onServiceConnected()
    {
        super.onServiceConnected();
        sInstance = this;

        Log.i(TAG, "Accessibility input service connected");
    }

    @Override
    public boolean onUnbind(Intent intent)
    {
        sInstance = null;
        Log.i(TAG, "Accessibility input service unbound");
        return super.onUnbind(intent);
    }

    @Override
    public void onDestroy()
    {
        sInstance = null;
        super.onDestroy();
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event)
    {
        // Nothing.
    }

    @Override
    public void onInterrupt()
    {
        // Nothing.
    }

    // True while the user has the service enabled and the system has it bound.
    public static boolean isRunning()
    {
        return sInstance != null;
    }

    // The service itself while it is bound, null otherwise. Windows added through it may be accessibility
    // overlays, which are shown above everything, including the screens of the system that hide the usual
    // overlays of applications (the settings, for one).
    public static Context overlayContext()
    {
        return sInstance;
    }

    // True if the user has enabled this service in the accessibility settings. Unlike isRunning() this
    // reads the settings directly, so it is reliable at startup before the system has bound the service.
    public static boolean isEnabled(Context context)
    {
        String services = Settings.Secure.getString(
            context.getContentResolver(), Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES);
        if (services == null || services.isEmpty())
            return false;

        ComponentName expected = new ComponentName(context, InputService.class);

        for (String entry : services.split(":"))
        {
            ComponentName parsed = ComponentName.unflattenFromString(entry);
            if (parsed != null && parsed.equals(expected))
                return true;
        }

        return false;
    }

    // True if the system has the service bound. After its process is killed the system marks an enabled
    // service as crashed and does not bind it again until the user turns it off and on.
    public static boolean isBound(Context context)
    {
        AccessibilityManager manager =
            (AccessibilityManager) context.getSystemService(Context.ACCESSIBILITY_SERVICE);
        if (manager == null)
            return false;

        ComponentName expected = new ComponentName(context, InputService.class);

        for (AccessibilityServiceInfo info :
             manager.getEnabledAccessibilityServiceList(AccessibilityServiceInfo.FEEDBACK_ALL_MASK))
        {
            ServiceInfo service = info.getResolveInfo().serviceInfo;
            if (expected.equals(new ComponentName(service.packageName, service.name)))
                return true;
        }

        return false;
    }

    // Opens the system accessibility settings at this service so the user can enable it. Tries, in
    // order: the per-service details page (stock Android 10+), then the accessibility list scrolled to
    // the service via the fragment-args extras (honoured by several skins), then the plain list. Skins
    // that ignore the deep link (e.g. some Samsung builds) just land on the list.
    public static void openSettings(Context context)
    {
        String component = new ComponentName(context, InputService.class).flattenToString();

        Bundle args = new Bundle();
        args.putString(":settings:fragment_args_key", component);

        // 1. Per-service details page. The action constant is not exposed by every compile SDK, so it
        //    is used as a literal; the details fragment reads the target service from EXTRA_COMPONENT_NAME.
        //    Requires OPEN_ACCESSIBILITY_DETAILS_SETTINGS (declared in the manifest, Android 14+).
        //    resolveActivity avoids throwing on builds that do not handle the action.
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
        {
            Bundle details_args = new Bundle();
            details_args.putString(Intent.EXTRA_COMPONENT_NAME, component);

            Intent details = new Intent("android.settings.ACCESSIBILITY_DETAILS_SETTINGS");
            details.putExtra(Intent.EXTRA_COMPONENT_NAME, component);
            details.putExtra(":settings:show_fragment_args", details_args);
            details.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);

            if (details.resolveActivity(context.getPackageManager()) != null && startSafely(context, details))
                return;
        }

        // 2. Accessibility list, asking it to scroll to the service.
        Intent list = new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS);
        list.putExtra(":settings:fragment_args_key", component);
        list.putExtra(":settings:show_fragment_args", args);
        list.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (startSafely(context, list))
            return;

        // 3. Plain accessibility list.
        Intent plain = new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS);
        plain.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        startSafely(context, plain);
    }

    private static boolean startSafely(Context context, Intent intent)
    {
        try
        {
            context.startActivity(intent);
            return true;
        }
        catch (Throwable t)
        {
            Log.e(TAG, "Unable to start accessibility settings: " + intent.getAction(), t);
            return false;
        }
    }

    // Taps at (|x|, |y|). |durationMs| distinguishes a click from a long press.
    public static void tap(float x, float y, int durationMs)
    {
        dispatch(buildStroke(x, y, x, y, durationMs));
    }

    // Swipes (drags) from (|x1|, |y1|) to (|x2|, |y2|) over |durationMs|.
    public static void swipe(float x1, float y1, float x2, float y2, int durationMs)
    {
        dispatch(buildStroke(x1, y1, x2, y2, durationMs));
    }

    // Performs a global navigation action (AccessibilityService.GLOBAL_ACTION_*).
    public static void globalAction(int action)
    {
        final InputService service = sInstance;
        if (service == null)
            return;

        sHandler.post(() -> service.performGlobalAction(action));
    }

    // Commits |text| into the editor in focus the way a keyboard does.
    public static void commitText(String text)
    {
        final InputService service = sInstance;
        if (service == null || text == null || text.isEmpty())
            return;

        sHandler.post(() ->
        {
            InputMethod input_method = service.getInputMethod();
            if (input_method == null)
                return;

            InputMethod.AccessibilityInputConnection connection = input_method.getCurrentInputConnection();
            if (connection != null)
                connection.commitText(text, 1, null);
        });
    }

    // Sends a key (Android KeyEvent.KEYCODE_* with a meta state) to the editor in focus the way a keyboard
    // does.
    public static void injectKey(int keyCode, int metaState)
    {
        final InputService service = sInstance;
        if (service == null)
            return;

        sHandler.post(() -> service.sendKey(keyCode, metaState));
    }

    private void sendKey(int keyCode, int metaState)
    {
        InputMethod input_method = getInputMethod();
        if (input_method == null)
            return;

        InputMethod.AccessibilityInputConnection connection = input_method.getCurrentInputConnection();
        if (connection == null)
            return;

        // Enter performs the action of the editor (Go, Search, Done) unless the editor takes it as a key.
        if (keyCode == KeyEvent.KEYCODE_ENTER && KeyEvent.metaStateHasNoModifiers(metaState))
        {
            EditorInfo editor = input_method.getCurrentInputEditorInfo();
            if (editor != null && (editor.imeOptions & EditorInfo.IME_FLAG_NO_ENTER_ACTION) == 0)
            {
                int action = editor.imeOptions & EditorInfo.IME_MASK_ACTION;
                if (action != EditorInfo.IME_ACTION_NONE)
                {
                    connection.performEditorAction(action);
                    return;
                }
            }
        }

        final int flags = KeyEvent.FLAG_SOFT_KEYBOARD | KeyEvent.FLAG_KEEP_TOUCH_MODE;
        long now = SystemClock.uptimeMillis();

        connection.sendKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, keyCode, 0, metaState,
            KeyCharacterMap.VIRTUAL_KEYBOARD, 0, flags));
        connection.sendKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_UP, keyCode, 0, metaState,
            KeyCharacterMap.VIRTUAL_KEYBOARD, 0, flags));
    }

    private static GestureDescription.StrokeDescription buildStroke(float x1, float y1, float x2,
                                                                    float y2, int durationMs)
    {
        Path path = new Path();
        path.moveTo(x1, y1);
        if (x1 != x2 || y1 != y2)
            path.lineTo(x2, y2);

        return new GestureDescription.StrokeDescription(path, 0, Math.max(1, durationMs));
    }

    private static void dispatch(GestureDescription.StrokeDescription stroke)
    {
        final InputService service = sInstance;
        if (service == null || stroke == null)
            return;

        final GestureDescription gesture = new GestureDescription.Builder().addStroke(stroke).build();
        sHandler.post(() -> service.dispatchGesture(gesture, null, null));
    }
}
