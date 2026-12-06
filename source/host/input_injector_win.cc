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

#include "host/input_injector_win.h"

#include <QTimer>

#include <qt_windows.h>
#include <sas.h>

#include "base/logging.h"
#include "base/time_types.h"
#include "base/win/registry.h"
#include "common/keycode_converter.h"

namespace {

const char kSoftwareSASGenerationPath[] =
    "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";

const char kSoftwareSASGeneration[] = "SoftwareSASGeneration";

const MilliSeconds kTextInterval{ 25 };

//--------------------------------------------------------------------------------------------------
class ScopedSasPolicy
{
public:
    ScopedSasPolicy();
    ~ScopedSasPolicy();

    static const DWORD kNone = 0;
    static const DWORD kApplications = 2;

private:
    RegKey key_;
    DWORD old_state_ = kNone;

    Q_DISABLE_COPY_MOVE(ScopedSasPolicy)
};

//--------------------------------------------------------------------------------------------------
ScopedSasPolicy::ScopedSasPolicy()
{
    LONG status = key_.create(HKEY_LOCAL_MACHINE,
                              kSoftwareSASGenerationPath,
                              KEY_READ | KEY_WRITE);
    if (status != ERROR_SUCCESS)
    {
        LOG(ERROR) << "key.create failed:"
                   << SystemError::toString(static_cast<DWORD>(status));
        return;
    }

    status = key_.readValueDW(kSoftwareSASGeneration, &old_state_);
    if (status != ERROR_SUCCESS)
    {
        // The previous state is not defined.
        // Consider that the software generation of SAS has been disabled.
        old_state_ = kNone;
    }

    if (old_state_ < kApplications)
    {
        status = key_.writeValue(kSoftwareSASGeneration, kApplications);
        if (status != ERROR_SUCCESS)
        {
            LOG(ERROR) << "key.writeValue failed:"
                       << SystemError::toString(static_cast<DWORD>(status));
            key_.close();
        }
    }
}

//--------------------------------------------------------------------------------------------------
ScopedSasPolicy::~ScopedSasPolicy()
{
    if (!key_.isValid())
        return;

    LONG status = key_.writeValue(kSoftwareSASGeneration, old_state_);
    if (status != ERROR_SUCCESS)
    {
        LOG(ERROR) << "key.writeValue failed:"
                   << SystemError::toString(static_cast<DWORD>(status));
        return;
    }
}

//--------------------------------------------------------------------------------------------------
void injectSAS()
{
    HMODULE sas_dll = LoadLibraryExW(L"sas.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (sas_dll)
    {
        auto send_sas_proc = reinterpret_cast<decltype(SendSAS)*>(GetProcAddress(sas_dll, "SendSAS"));
        if (send_sas_proc)
        {
            ScopedSasPolicy sas_policy;
            send_sas_proc(FALSE);
        }
        else
        {
            PLOG(ERROR) << "Unable to load SendSAS function";
        }

        FreeLibrary(sas_dll);
    }
    else
    {
        PLOG(ERROR) << "Unable to load sas.dll";
    }
}

//--------------------------------------------------------------------------------------------------
void sendKeyboardScancode(WORD scancode, DWORD flags)
{
    INPUT input;
    memset(&input, 0, sizeof(input));

    input.type       = INPUT_KEYBOARD;
    input.ki.dwFlags = flags;
    input.ki.wScan   = scancode;

    if (!(flags & KEYEVENTF_UNICODE))
    {
        input.ki.wScan &= 0xFF;

        if ((scancode & 0xFF00) != 0x0000)
            input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }

    // Do the keyboard event.
    if (!SendInput(1, &input, sizeof(input)))
        PLOG(ERROR) << "SendInput failed";
}

//--------------------------------------------------------------------------------------------------
// Sends a mouse event that carries no position: without MOUSEEVENTF_MOVE the cursor stays put and
// only the button state in |flags| is applied.
void sendMouseButtons(DWORD flags, DWORD mouse_data)
{
    INPUT input;
    memset(&input, 0, sizeof(input));

    input.type          = INPUT_MOUSE;
    input.mi.mouseData  = mouse_data;
    input.mi.dwFlags    = flags;

    if (!SendInput(1, &input, sizeof(input)))
        PLOG(ERROR) << "SendInput failed";
}

//--------------------------------------------------------------------------------------------------
void sendKeyboardVirtualKey(WORD key_code, DWORD flags)
{
    INPUT input;
    memset(&input, 0, sizeof(input));

    input.type       = INPUT_KEYBOARD;
    input.ki.wVk     = key_code;
    input.ki.dwFlags = flags;
    input.ki.wScan   = static_cast<WORD>(MapVirtualKeyW(key_code, MAPVK_VK_TO_VSC));

    // Do the keyboard event.
    if (!SendInput(1, &input, sizeof(input)))
        PLOG(ERROR) << "SendInput failed";
}

//--------------------------------------------------------------------------------------------------
void sendKeyboardUnicodeChar(WORD unicode_char, DWORD flags)
{
    INPUT input;
    memset(&input, 0, sizeof(input));

    input.type = INPUT_KEYBOARD;
    input.ki.dwFlags = KEYEVENTF_UNICODE | flags;
    input.ki.wScan = unicode_char;

    // Do the keyboard event.
    if (!SendInput(1, &input, sizeof(input)))
        PLOG(ERROR) << "SendInput failed";
}

} // namespace

//--------------------------------------------------------------------------------------------------
InputInjectorWin::InputInjectorWin(QObject* parent)
    : InputInjector(Type::WINDOWS, parent),
      text_timer_(new QTimer(this))
{
    LOG(INFO) << "Ctor";

    text_timer_->setInterval(kTextInterval);
    text_timer_->setTimerType(Qt::PreciseTimer);
    connect(text_timer_, &QTimer::timeout, this, &InputInjectorWin::onTextTimer);

    QTimer* repeated_timer = new QTimer(this);

    connect(repeated_timer, &QTimer::timeout, this, [this]()
    {
        BlockInput(!!block_input_);
    });

    repeated_timer->setInterval(Seconds(5));
    repeated_timer->setTimerType(Qt::CoarseTimer);
    repeated_timer->start();
}

//--------------------------------------------------------------------------------------------------
InputInjectorWin::~InputInjectorWin()
{
    LOG(INFO) << "Dtor";

    setBlockInputImpl(false);
    InputInjectorWin::releaseAllInput();
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::setScreenInfo(const QSize& desktop_size, const QPoint& screen_offset)
{
    desktop_size_ = desktop_size;
    screen_offset_ = screen_offset;
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::setBlockInput(bool enable)
{
    setBlockInputImpl(enable);
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::injectKeyEvent(const proto::input::KeyEvent& event)
{
    if (pending_input_.isEmpty())
    {
        injectKey(event);
        return;
    }

    PendingInput input;
    input.key = event;
    pending_input_.enqueue(input);
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::injectTextEvent(const proto::input::TextEvent& event)
{
    PendingInput input;
    input.text = truncatedText(event.text());
    if (input.text.isEmpty())
        return;

    pending_input_.enqueue(input);

    if (text_timer_->isActive())
        return;

    text_timer_->start();
    onTextTimer();
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::injectMouseEvent(const proto::input::MouseEvent& event)
{
    switchToInputDesktop();

    if (desktop_size_.width() <= 1 || desktop_size_.height() <= 1)
        desktop_size_ = QSize(GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));

    if (desktop_size_.width() <= 1 || desktop_size_.height() <= 1)
    {
        LOG(ERROR) << "Invalid desktop size:" << desktop_size_;
        return;
    }

    // Translate the coordinates of the cursor into the coordinates of the virtual screen. The client
    // coordinates are untrusted; clamp them into the screen and compute in 64-bit so the intermediate
    // multiply by 65535 cannot overflow a signed int.
    const qint64 max_x = desktop_size_.width() - 1;
    const qint64 max_y = desktop_size_.height() - 1;

    const qint64 x = qBound<qint64>(0, static_cast<qint64>(event.x()) + screen_offset_.x(), max_x);
    const qint64 y = qBound<qint64>(0, static_cast<qint64>(event.y()) + screen_offset_.y(), max_y);

    QPoint pos(static_cast<int>((x * 65535) / max_x), static_cast<int>((y * 65535) / max_y));

    DWORD flags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    DWORD mouse_data = 0;

    if (pos != last_mouse_pos_)
    {
        flags |= MOUSEEVENTF_MOVE;
        last_mouse_pos_ = pos;
    }

    quint32 mask = event.mask();

    // If the host is configured to swap left & right buttons.
    static bool swap_buttons = !!GetSystemMetrics(SM_SWAPBUTTON);

    bool prev = (last_mouse_mask_ & proto::input::MouseEvent::LEFT_BUTTON) != 0;
    bool curr = (mask & proto::input::MouseEvent::LEFT_BUTTON) != 0;
    if (curr != prev)
    {
        if (!swap_buttons)
            flags |= (curr ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP);
        else
            flags |= (curr ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP);
    }

    prev = (last_mouse_mask_ & proto::input::MouseEvent::MIDDLE_BUTTON) != 0;
    curr = (mask & proto::input::MouseEvent::MIDDLE_BUTTON) != 0;
    if (curr != prev)
    {
        flags |= (curr ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP);
    }

    prev = (last_mouse_mask_ & proto::input::MouseEvent::RIGHT_BUTTON) != 0;
    curr = (mask & proto::input::MouseEvent::RIGHT_BUTTON) != 0;
    if (curr != prev)
    {
        if (!swap_buttons)
            flags |= (curr ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP);
        else
            flags |= (curr ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP);
    }

    prev = (last_mouse_mask_ & proto::input::MouseEvent::BACK_BUTTON) != 0;
    curr = (mask & proto::input::MouseEvent::BACK_BUTTON) != 0;
    if (curr != prev)
    {
        flags |= (curr ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP);
        mouse_data = XBUTTON1;
    }

    prev = (last_mouse_mask_ & proto::input::MouseEvent::FORWARD_BUTTON) != 0;
    curr = (mask & proto::input::MouseEvent::FORWARD_BUTTON) != 0;
    if (curr != prev)
    {
        flags |= (curr ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP);
        mouse_data = XBUTTON2;
    }

    if (mask & proto::input::MouseEvent::WHEEL_UP)
    {
        flags |= MOUSEEVENTF_WHEEL;
        mouse_data = static_cast<DWORD>(WHEEL_DELTA);
    }
    else if (mask & proto::input::MouseEvent::WHEEL_DOWN)
    {
        flags |= MOUSEEVENTF_WHEEL;
        mouse_data = static_cast<DWORD>(-WHEEL_DELTA);
    }

    INPUT input;
    memset(&input, 0, sizeof(input));

    input.type = INPUT_MOUSE;
    input.mi.dx = pos.x();
    input.mi.dy = pos.y();
    input.mi.mouseData = mouse_data;
    input.mi.dwFlags = flags;

    // Do the mouse event.
    if (!SendInput(1, &input, sizeof(input)))
    {
        PLOG(ERROR) << "SendInput failed";
    }

    // The horizontal wheel is a separate event: its delta also travels in mouseData, which cannot be
    // shared with the vertical wheel or the X buttons in a single INPUT. A positive value scrolls
    // right (per MOUSEEVENTF_HWHEEL).
    if (mask & (proto::input::MouseEvent::WHEEL_LEFT | proto::input::MouseEvent::WHEEL_RIGHT))
    {
        INPUT hwheel;
        memset(&hwheel, 0, sizeof(hwheel));

        hwheel.type = INPUT_MOUSE;
        hwheel.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        hwheel.mi.mouseData = (mask & proto::input::MouseEvent::WHEEL_RIGHT)
            ? static_cast<DWORD>(WHEEL_DELTA) : static_cast<DWORD>(-WHEEL_DELTA);

        if (!SendInput(1, &hwheel, sizeof(hwheel)))
        {
            PLOG(ERROR) << "SendInput (hwheel) failed";
        }
    }

    last_mouse_mask_ = mask;
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::injectTouchEvent(const proto::input::TouchEvent& event)
{
    switchToInputDesktop();

    if (!touch_injector_)
        touch_injector_ = std::make_unique<TouchInjector>();

    touch_injector_->injectTouchEvent(event);
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::releaseAllInput()
{
    pending_input_.clear();
    text_timer_->stop();

    for (const auto& key : std::as_const(pressed_keys_))
    {
        int scancode = KeycodeConverter::usbKeycodeToNativeKeycode(key);
        if (scancode != KeycodeConverter::invalidNativeKeycode())
            sendKeyboardScancode(static_cast<WORD>(scancode), KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP);
        else
            LOG(ERROR) << "Invalid key code:" << key;
    }

    pressed_keys_.clear();

    if (!last_mouse_mask_)
        return;

    // The buttons were pressed through the swapped mapping if the host has one, so they have to be
    // released through it as well.
    static const bool swap_buttons = !!GetSystemMetrics(SM_SWAPBUTTON);

    DWORD flags = 0;

    if (last_mouse_mask_ & proto::input::MouseEvent::LEFT_BUTTON)
        flags |= swap_buttons ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;

    if (last_mouse_mask_ & proto::input::MouseEvent::RIGHT_BUTTON)
        flags |= swap_buttons ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_RIGHTUP;

    if (last_mouse_mask_ & proto::input::MouseEvent::MIDDLE_BUTTON)
        flags |= MOUSEEVENTF_MIDDLEUP;

    if (flags)
        sendMouseButtons(flags, 0);

    // Both X buttons travel in mouseData, so they cannot share one event.
    if (last_mouse_mask_ & proto::input::MouseEvent::BACK_BUTTON)
        sendMouseButtons(MOUSEEVENTF_XUP, XBUTTON1);

    if (last_mouse_mask_ & proto::input::MouseEvent::FORWARD_BUTTON)
        sendMouseButtons(MOUSEEVENTF_XUP, XBUTTON2);

    last_mouse_mask_ = 0;
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::onTextTimer()
{
    if (pending_input_.isEmpty())
    {
        text_timer_->stop();
        return;
    }

    switchToInputDesktop();

    QString& text = pending_input_.head().text;
    const qsizetype length = (text.size() > 1 && text.at(0).isHighSurrogate()) ? 2 : 1;

    for (qsizetype i = 0; i < length; ++i)
    {
        const QChar character = text.at(i);

        if (character == u'\n')
        {
            // The WM_CHAR event generated for carriage return is '\r', not '\n', and some
            // applications may check for VK_RETURN explicitly, so handle newlines specially.
            sendKeyboardVirtualKey(VK_RETURN, 0);
            sendKeyboardVirtualKey(VK_RETURN, KEYEVENTF_KEYUP);
        }

        sendKeyboardUnicodeChar(character.unicode(), 0);
        sendKeyboardUnicodeChar(character.unicode(), KEYEVENTF_KEYUP);
    }

    text.remove(0, length);
    if (!text.isEmpty())
        return;

    pending_input_.dequeue();

    while (!pending_input_.isEmpty() && pending_input_.head().text.isEmpty())
        injectKey(pending_input_.dequeue().key);
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::injectKey(const proto::input::KeyEvent& event)
{
    switchToInputDesktop();

    if (event.flags() & proto::input::KeyEvent::PRESSED)
    {
        pressed_keys_.insert(event.usb_keycode());

        if (event.usb_keycode() == KeycodeConverter::kUsbDelete && isCtrlAndAltPressed())
        {
            LOG(INFO) << "CTRL+ALT+DEL detected";
            injectSAS();
            return;
        }
    }
    else
    {
        if (!pressed_keys_.contains(event.usb_keycode()))
        {
            LOG(INFO) << "No pressed key in the list";
            return;
        }

        pressed_keys_.remove(event.usb_keycode());
    }

    int scancode = KeycodeConverter::usbKeycodeToNativeKeycode(event.usb_keycode());
    if (scancode == KeycodeConverter::invalidNativeKeycode())
    {
        LOG(ERROR) << "Invalid key code:" << event.usb_keycode();
        return;
    }

    // The toggle (on/off) state is the low-order bit of GetKeyState; the high bit is the pressed
    // state, which must not be mistaken for the lock being on.
    bool prev_state = (GetKeyState(VK_CAPITAL) & 0x0001) != 0;
    bool curr_state = (event.flags() & proto::input::KeyEvent::CAPSLOCK) != 0;

    if (prev_state != curr_state)
    {
        sendKeyboardVirtualKey(VK_CAPITAL, 0);
        sendKeyboardVirtualKey(VK_CAPITAL, KEYEVENTF_KEYUP);
    }

    prev_state = (GetKeyState(VK_NUMLOCK) & 0x0001) != 0;
    curr_state = (event.flags() & proto::input::KeyEvent::NUMLOCK) != 0;

    if (prev_state != curr_state)
    {
        sendKeyboardVirtualKey(VK_NUMLOCK, 0);
        sendKeyboardVirtualKey(VK_NUMLOCK, KEYEVENTF_KEYUP);
    }

    DWORD flags = KEYEVENTF_SCANCODE;

    if (!(event.flags() & proto::input::KeyEvent::PRESSED))
        flags |= KEYEVENTF_KEYUP;

    sendKeyboardScancode(static_cast<WORD>(scancode), flags);
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::switchToInputDesktop()
{
    // Switch to the desktop receiving user input if different from the current one.
    Desktop input_desktop(Desktop::inputDesktop());

    if (!input_desktop.isValid() || desktop_.isSame(input_desktop))
        return;

    // If setThreadDesktop() fails, the thread keeps its current desktop; injection then lands on the
    // wrong desktop until a later switch succeeds.
    if (!desktop_.setThreadDesktop(std::move(input_desktop)))
        LOG(WARNING) << "Unable to switch to the input desktop";
}

//--------------------------------------------------------------------------------------------------
bool InputInjectorWin::isCtrlAndAltPressed()
{
    bool ctrl_pressed = false;
    bool alt_pressed = false;

    for (const auto& key : std::as_const(pressed_keys_))
    {
        if (key == KeycodeConverter::kUsbLeftCtrl || key == KeycodeConverter::kUsbRightCtrl)
            ctrl_pressed = true;

        if (key == KeycodeConverter::kUsbLeftAlt || key == KeycodeConverter::kUsbRightAlt)
            alt_pressed = true;
    }

    return ctrl_pressed && alt_pressed;
}

//--------------------------------------------------------------------------------------------------
void InputInjectorWin::setBlockInputImpl(bool enable)
{
    block_input_ = enable;
    BlockInput(!!enable);
}
