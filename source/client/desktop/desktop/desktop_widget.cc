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

#include "client/desktop/desktop/desktop_widget.h"

#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QSvgRenderer>
#include <QWheelEvent>

#include <cmath>

#include "base/gui_application.h"
#include "base/logging.h"
#include "base/time_types.h"
#include "base/desktop/frame.h"
#include "client/desktop/desktop/keyboard_hook.h"
#include "common/keycode_converter.h"
#include "proto/desktop_input.h"

#if defined(Q_OS_WINDOWS)
#include <qt_windows.h>
#endif // defined(Q_OS_WINDOWS)

#if defined(Q_OS_LINUX)
#include "base/linux/x11_headers.h"
#endif // defined(Q_OS_LINUX)

#if defined(Q_OS_MACOS)
#include <CoreGraphics/CGEventSource.h>
#endif // defined(Q_OS_MACOS)

namespace {

constexpr quint32 kWheelMask =
    proto::input::MouseEvent::WHEEL_DOWN | proto::input::MouseEvent::WHEEL_UP |
    proto::input::MouseEvent::WHEEL_LEFT | proto::input::MouseEvent::WHEEL_RIGHT;

//--------------------------------------------------------------------------------------------------
quint32 lockKeyFlags()
{
    quint32 flags = 0;

#if defined(Q_OS_WINDOWS)
    if (GetKeyState(VK_CAPITAL) != 0)
        flags |= proto::input::KeyEvent::CAPSLOCK;
    if (GetKeyState(VK_NUMLOCK) != 0)
        flags |= proto::input::KeyEvent::NUMLOCK;
#elif defined(Q_OS_LINUX)
    Display* display = XOpenDisplay(nullptr);
    if (!display)
    {
        LOG(ERROR) << "XOpenDisplay failed";
        return flags;
    }

    unsigned state = 0;
    XkbGetIndicatorState(display, XkbUseCoreKbd, &state);
    XCloseDisplay(display);

    if (state & 1)
        flags |= proto::input::KeyEvent::CAPSLOCK;
    if (state & 2)
        flags |= proto::input::KeyEvent::NUMLOCK;
#elif defined(Q_OS_MACOS)
    CGEventFlags event_flags = CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
    if (event_flags & kCGEventFlagMaskAlphaShift)
        flags |= proto::input::KeyEvent::CAPSLOCK;

    // Without NumLock.
    flags |= proto::input::KeyEvent::NUMLOCK;
#else
#warning Platform support not implemented
#endif

    return flags;
}

//--------------------------------------------------------------------------------------------------
bool isModifierKey(int key)
{
    return key == Qt::Key_Control || key == Qt::Key_Alt || key == Qt::Key_Shift || key == Qt::Key_Meta;
}

} // namespace

//--------------------------------------------------------------------------------------------------
DesktopWidget::DesktopWidget(QWidget* parent)
    : QWidget(parent),
      keyboard_hook_(KeyboardHook::create(this)),
      error_timer_(new QTimer(this))
{
    LOG(INFO) << "Ctor";

    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAttribute(Qt::WA_NoSystemBackground);
    setMouseTracking(true);

    if (keyboard_hook_)
        connect(keyboard_hook_, &KeyboardHook::sig_keyEvent, this, &DesktopWidget::onHookKeyEvent);

    connect(error_timer_, &QTimer::timeout, this, [this]()
    {
        if (last_error_code_ != proto::video::ERROR_CODE_OK)
        {
            current_error_code_ = last_error_code_;

            if (frame_.isValid())
            {
                const SharedFrame::ReadAccess lock = frame_.read();
                error_image_ = std::make_unique<QImage>(
                    frame_image_.convertToFormat(QImage::Format_Grayscale8));
            }
        }

        error_timer_->stop();
        update();
    });

    connect(static_cast<QApplication*>(QApplication::instance()), &QApplication::applicationStateChanged,
            this, [this](Qt::ApplicationState state)
    {
        LOG(INFO) << "Application state changed:" << state;
        if (state != Qt::ApplicationActive)
        {
            releaseKeyboardButtons();
            releaseMouseButtons();
        }
    });
}

//--------------------------------------------------------------------------------------------------
DesktopWidget::~DesktopWidget()
{
    LOG(INFO) << "Dtor";
    enableKeyHooks(false);
}

//--------------------------------------------------------------------------------------------------
QSize DesktopWidget::frameSize() const
{
    return frame_.size();
}

//--------------------------------------------------------------------------------------------------
bool DesktopWidget::hasFrame() const
{
    return frame_.isValid();
}

//--------------------------------------------------------------------------------------------------
QImage DesktopWidget::frameImage() const
{
    if (!frame_.isValid())
        return QImage();

    // Deep copy under the read lock so the caller (screenshot) can use it without holding the lock.
    const SharedFrame::ReadAccess lock = frame_.read();
    return frame_image_.copy();
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::setDesktopFrame(SharedFrame frame)
{
    frame_ = std::move(frame);
    if (!frame_.isValid())
    {
        frame_image_ = QImage();
        return;
    }

    const SharedFrame::ReadAccess access = frame_.read();
    const Frame& source = access.get();
    const QSize& frame_size = source.size();
    frame_image_ = QImage(source.frameData(), frame_size.width(), frame_size.height(),
                          source.stride(), QImage::Format_RGB32);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::setDesktopFrameError(proto::video::ErrorCode error_code)
{
    if (last_error_code_ == error_code)
        return;

    LOG(INFO) << "Video error detected:" << error_code;
    last_error_code_ = error_code;

    if (!frame_.isValid())
    {
        current_error_code_ = error_code;
        error_timer_->stop();
        update();
        return;
    }

    error_timer_->start(MilliSeconds(1500));
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::drawDesktopFrame(const QList<QRect>& dirty_rects)
{
    error_timer_->stop();

    bool full_update = false;

    if (current_error_code_ != proto::video::ERROR_CODE_OK)
    {
        error_image_.reset();
        full_update = true;
    }

    last_error_code_ = proto::video::ERROR_CODE_OK;
    current_error_code_ = proto::video::ERROR_CODE_OK;

    if (full_update || !frame_.isValid() || dirty_rects.isEmpty())
    {
        update();
        return;
    }

    const QSize frame_size = frame_.size();
    QSize widget_size = size();
    QRect widget_rect = rect();

    double scale_x = double(widget_size.width()) / double(frame_size.width());
    double scale_y = double(widget_size.height()) / double(frame_size.height());

    for (const QRect& frame_rect : std::as_const(dirty_rects))
    {
        int left = int(std::floor(double(frame_rect.left()) * scale_x)) - 1;
        int top = int(std::floor(double(frame_rect.top()) * scale_y)) - 1;
        int right = int(std::ceil(double(frame_rect.right() + 1) * scale_x));
        int bottom = int(std::ceil(double(frame_rect.bottom() + 1) * scale_y));

        QRect update_rect = QRect(QPoint(left, top), QPoint(right, bottom)) & widget_rect;
        if (!update_rect.isEmpty())
            update(update_rect);
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::setCursorShape(QPixmap&& cursor_shape, const QPoint& hotspot)
{
    remote_cursor_shape_ = std::move(cursor_shape);
    remote_cursor_hotspot_ = hotspot;

    if (remote_cursor_shape_.isNull())
    {
        setCursor(QCursor(Qt::ArrowCursor));
        return;
    }

    setCursor(QCursor(remote_cursor_shape_, hotspot.x(), hotspot.y()));
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::setCursorPosition(const QPointF& relative_position)
{
    remote_cursor_pos_ = QPointF(std::clamp(relative_position.x(), 0.0, 1.0),
                                 std::clamp(relative_position.y(), 0.0, 1.0));
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::setHostOs(HostOs os)
{
    host_os_ = os;
    setAttribute(Qt::WA_InputMethodEnabled, os == HostOs::ANDROID_OS);
    enableKeyHooks(enable_key_sequenses_ && hasFocus());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::doMouseEvent(QEvent::Type event_type,
                                 const Qt::MouseButtons& buttons,
                                 const QPoint& pos,
                                 const QPoint& delta)
{
    if (!frame_.isValid())
        return;

    quint32 mask;

    if (event_type == QMouseEvent::MouseMove)
    {
        mask = prev_mask_;
    }
    else
    {
        mask = 0;

        if (buttons & Qt::LeftButton)
            mask |= proto::input::MouseEvent::LEFT_BUTTON;

        if (buttons & Qt::MiddleButton)
            mask |= proto::input::MouseEvent::MIDDLE_BUTTON;

        if (buttons & Qt::RightButton)
            mask |= proto::input::MouseEvent::RIGHT_BUTTON;

        if (buttons & Qt::BackButton)
            mask |= proto::input::MouseEvent::BACK_BUTTON;

        if (buttons & Qt::ForwardButton)
            mask |= proto::input::MouseEvent::FORWARD_BUTTON;
    }

    int wheel_steps = 0;

    if (event_type == QEvent::Wheel)
    {
        // Vertical takes priority over horizontal when a single event carries both axes.
        if (delta.y() != 0)
        {
            if (delta.y() < 0)
            {
                mask |= proto::input::MouseEvent::WHEEL_DOWN;
                wheel_steps = -delta.y() / QWheelEvent::DefaultDeltasPerStep;
            }
            else
            {
                mask |= proto::input::MouseEvent::WHEEL_UP;
                wheel_steps = delta.y() / QWheelEvent::DefaultDeltasPerStep;
            }
        }
        else if (delta.x() != 0)
        {
            // Qt reports a positive x delta for a scroll to the left.
            if (delta.x() < 0)
            {
                mask |= proto::input::MouseEvent::WHEEL_RIGHT;
                wheel_steps = -delta.x() / QWheelEvent::DefaultDeltasPerStep;
            }
            else
            {
                mask |= proto::input::MouseEvent::WHEEL_LEFT;
                wheel_steps = delta.x() / QWheelEvent::DefaultDeltasPerStep;
            }
        }

        if (!wheel_steps)
            wheel_steps = 1;
    }

    if (prev_pos_ != pos || prev_mask_ != mask)
    {
        prev_pos_ = pos;
        prev_mask_ = mask & ~kWheelMask;

        proto::input::MouseEvent event;
        event.set_x(pos.x());
        event.set_y(pos.y());
        event.set_mask(mask);

        if (mask & kWheelMask)
        {
            for (int i = 0; i < wheel_steps; ++i)
                emit sig_mouseEvent(event);
        }
        else
        {
            emit sig_mouseEvent(event);
        }
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::doKeyEvent(QKeyEvent* event)
{
    int key = event->key();
    if (key == Qt::Key_CapsLock || key == Qt::Key_NumLock)
        return;

    if (event->type() == QEvent::KeyPress && host_os_ == HostOs::ANDROID_OS)
    {
        const QString text = KeycodeConverter::printableText(event);
        if (!text.isEmpty())
        {
            proto::input::TextEvent text_event;
            text_event.set_text(text.toStdString());
            emit sig_textEvent(text_event);
            return;
        }
    }

    const quint32 flags = ((event->type() == QEvent::KeyPress) ? proto::input::KeyEvent::PRESSED : 0) | lockKeyFlags();

    quint32 usb_keycode;

#if !defined(Q_OS_MACOS)
    quint32 scan_code = event->nativeScanCode();

#if defined(Q_OS_WINDOWS)
    // Qt reports the scan code of an extended key as 0xE0xx, the table has it as 0x01xx.
    if ((scan_code & 0xFF00) == 0xE000)
        scan_code = (scan_code & 0xFF) | 0x100;
#endif // defined(Q_OS_WINDOWS)

    usb_keycode = KeycodeConverter::nativeKeycodeToUsbKeycode(static_cast<int>(scan_code));
#else
    if (isModifierKey(key))
        usb_keycode = KeycodeConverter::qtKeycodeToUsbKeycode(key);
    else
        usb_keycode = KeycodeConverter::nativeKeycodeToUsbKeycode(event->nativeVirtualKey());
#endif

    if (usb_keycode == KeycodeConverter::invalidUsbKeycode())
        return;

    if (!enable_key_sequenses_ &&
        (usb_keycode == KeycodeConverter::kUsbLeftMeta || usb_keycode == KeycodeConverter::kUsbRightMeta))
        return;

    executeKeyEvent(usb_keycode, flags);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::doKeyEvent(quint32 usb_keycode, bool pressed)
{
    executeKeyEvent(usb_keycode, (pressed ? proto::input::KeyEvent::PRESSED : 0) | lockKeyFlags());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::executeKeyCombination(QKeyCombination key_sequence)
{
    const quint32 flags = lockKeyFlags();

    int combined_key_sequence = key_sequence.toCombined();

    quint32 key = KeycodeConverter::qtKeycodeToUsbKeycode(
        combined_key_sequence & ~Qt::KeyboardModifierMask);
    if (key == KeycodeConverter::invalidUsbKeycode())
        return;

    proto::input::KeyEvent event;
    event.set_flags(flags | proto::input::KeyEvent::PRESSED);

    if (combined_key_sequence & Qt::AltModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftAlt);
        emit sig_keyEvent(event);
    }

    if (combined_key_sequence & Qt::ControlModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftCtrl);
        emit sig_keyEvent(event);
    }

    if (combined_key_sequence & Qt::ShiftModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftShift);
        emit sig_keyEvent(event);
    }

    if (combined_key_sequence & Qt::MetaModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftMeta);
        emit sig_keyEvent(event);
    }

    event.set_usb_keycode(key);
    emit sig_keyEvent(event);

    event.set_flags(flags);

    event.set_usb_keycode(key);
    emit sig_keyEvent(event);

    if (combined_key_sequence & Qt::MetaModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftMeta);
        emit sig_keyEvent(event);
    }

    if (combined_key_sequence & Qt::ShiftModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftShift);
        emit sig_keyEvent(event);
    }

    if (combined_key_sequence & Qt::ControlModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftCtrl);
        emit sig_keyEvent(event);
    }

    if (combined_key_sequence & Qt::AltModifier)
    {
        event.set_usb_keycode(KeycodeConverter::kUsbLeftAlt);
        emit sig_keyEvent(event);
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::enableKeyCombinations(bool enable)
{
    enable_key_sequenses_ = enable;
    enableKeyHooks(enable && hasFocus());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::enableRemoteCursorPosition(bool enable)
{
    enable_remote_cursor_pos_ = enable;
    update();
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::userLeftFromWindow()
{
    releaseMouseButtons();
    releaseKeyboardButtons();
}

//--------------------------------------------------------------------------------------------------
bool DesktopWidget::event(QEvent* event)
{
    // An accepted override keeps the key away from the shortcuts and the menu bar of the window.
    if (event->type() == QEvent::ShortcutOverride)
    {
        event->accept();
        return true;
    }

    return QWidget::event(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::paintEvent(QPaintEvent* /* event */)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);

    if (current_error_code_ == proto::video::ERROR_CODE_OK)
    {
        if (!frame_image_.isNull())
        {
            {
                // The video worker thread writes this buffer in place; the read access holds the
                // lock so we never paint a half-written frame.
                const SharedFrame::ReadAccess lock = frame_.read();
                painter.drawImage(rect(), frame_image_);
            }

            if (enable_remote_cursor_pos_)
            {
                const QPoint cursor_pos(int(remote_cursor_pos_.x() * width()),
                                        int(remote_cursor_pos_.y() * height()));

                if (!remote_cursor_shape_.isNull())
                {
                    painter.drawPixmap(QRect(cursor_pos - remote_cursor_hotspot_,
                                              remote_cursor_shape_.size()),
                                        remote_cursor_shape_,
                                        remote_cursor_shape_.rect());
                }
                else
                {
                    painter.setBrush(QBrush(Qt::black));
                    painter.setPen(QPen(Qt::white));
                    painter.drawEllipse(cursor_pos, 3, 3);
                }
            }
        }
    }
    else
    {
        const int kTableWidth = 480;
        const int kTableHeight = 100;
        const int kBorderSize = 1;
        const int kTitleHeight = 30;
        const qreal kCornerRadius = 8;

        const QRect table_rect(width() / 2 - kTableWidth / 2,
                               height() / 2 - kTableHeight / 2,
                               kTableWidth,
                               kTableHeight);

        QRect title_rect(table_rect.x() + kBorderSize,
                         table_rect.y() + kBorderSize,
                         table_rect.width() - (kBorderSize * 2),
                         kTitleHeight);

        QRect message_rect(table_rect.x() + kBorderSize,
                           title_rect.bottom() + kBorderSize,
                           table_rect.width() - (kBorderSize * 2),
                           table_rect.height() - kTitleHeight - (kBorderSize * 2));

        if (error_image_)
            painter.drawImage(rect(), *error_image_);

        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(167, 167, 167));
        painter.drawRoundedRect(table_rect, kCornerRadius, kCornerRadius);

        QPainterPath inner_path;
        inner_path.addRoundedRect(
            QRectF(table_rect).adjusted(kBorderSize, kBorderSize, -kBorderSize, -kBorderSize),
            kCornerRadius - kBorderSize, kCornerRadius - kBorderSize);

        QPainterPath title_path;
        title_path.addRect(title_rect);
        painter.fillPath(inner_path.intersected(title_path), QColor(207, 207, 207));

        QPainterPath message_path;
        message_path.addRect(message_rect);
        painter.fillPath(inner_path.intersected(message_path), QColor(255, 255, 255));
        painter.restore();

        QImage icon = GuiApplication::svgImage(":/img/computer.svg", QSize(24, 24));
        QPoint icon_pos(title_rect.x() + 8, title_rect.y() + (kTitleHeight / 2) - (icon.height() / 2));

        title_rect.setLeft(icon_pos.x() + icon.width() + 8);

        painter.setPen(Qt::black);

        painter.drawImage(icon_pos, icon);
        painter.drawText(title_rect, Qt::AlignVCenter, "Aspia");

        QString message;
        switch (last_error_code_)
        {
            case proto::video::ERROR_CODE_PAUSED:
                message = tr("The session was paused by a remote user");
                break;
            case proto::video::ERROR_CODE_TEMPORARY:
                message = tr("The session is temporarily unavailable");
                break;
            case proto::video::ERROR_CODE_PERMANENT:
                message = tr("The session is permanently unavailable");
                break;
            case proto::video::ERROR_CODE_CONFIRMATION_PENDING:
                message = tr("Waiting for the remote user to confirm screen capture");
                break;
            case proto::video::ERROR_CODE_SCREEN_LOCKED:
                message = tr("The remote device screen is locked");
                break;
            default:
                message = tr("Error while receiving video stream: %1").arg(last_error_code_);
                break;
        }

        painter.drawText(message_rect, Qt::AlignCenter, message);
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::mouseMoveEvent(QMouseEvent* event)
{
    doMouseEvent(event->type(), event->buttons(), event->pos());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::mousePressEvent(QMouseEvent* event)
{
    doMouseEvent(event->type(), event->buttons(), event->pos());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::mouseReleaseEvent(QMouseEvent* event)
{
    doMouseEvent(event->type(), event->buttons(), event->pos());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    doMouseEvent(event->type(), event->buttons(), event->pos());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::keyPressEvent(QKeyEvent* event)
{
    doKeyEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::keyReleaseEvent(QKeyEvent* event)
{
    doKeyEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::inputMethodEvent(QInputMethodEvent* event)
{
    const QString text = event->commitString();
    if (!text.isEmpty())
    {
        proto::input::TextEvent text_event;
        text_event.set_text(text.toStdString());
        emit sig_textEvent(text_event);
    }

    event->accept();
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::leaveEvent(QEvent* event)
{
    // When the mouse cursor leaves the widget area, release all the mouse buttons.
    releaseMouseButtons();
    QWidget::leaveEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::focusInEvent(QFocusEvent* event)
{
    enableKeyHooks(enable_key_sequenses_);
    QWidget::focusInEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::focusOutEvent(QFocusEvent* event)
{
    enableKeyHooks(false);
    userLeftFromWindow();
    QWidget::focusOutEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::onHookKeyEvent(quint32 usb_keycode, bool pressed, const QList<quint32>& modifiers)
{
    for (const quint32 modifier : modifiers)
    {
        if (!remote_pressed_keys_.contains(modifier))
            executeKeyEvent(modifier, proto::input::KeyEvent::PRESSED | lockKeyFlags());
    }

    executeKeyEvent(usb_keycode, (pressed ? proto::input::KeyEvent::PRESSED : 0) | lockKeyFlags());
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::executeKeyEvent(quint32 usb_keycode, quint32 flags)
{
    if (flags & proto::input::KeyEvent::PRESSED)
        remote_pressed_keys_.insert(usb_keycode);
    else
        remote_pressed_keys_.remove(usb_keycode);

    proto::input::KeyEvent event;
    event.set_usb_keycode(usb_keycode);
    event.set_flags(flags);

    emit sig_keyEvent(event);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::enableKeyHooks(bool enable)
{
    if (keyboard_hook_)
        keyboard_hook_->setEnabled(enable && host_os_ != HostOs::ANDROID_OS);
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::releaseMouseButtons()
{
    if (prev_mask_ == 0)
        return;

    proto::input::MouseEvent mouse_event;
    mouse_event.set_x(prev_pos_.x());
    mouse_event.set_y(prev_pos_.y());

    emit sig_mouseEvent(mouse_event);
    prev_mask_ = 0;
}

//--------------------------------------------------------------------------------------------------
void DesktopWidget::releaseKeyboardButtons()
{
    if (remote_pressed_keys_.empty())
        return;

    const quint32 flags = lockKeyFlags();

    proto::input::KeyEvent key_event;

    const bool ctrl_pressed = remote_pressed_keys_.contains(KeycodeConverter::kUsbLeftCtrl) ||
                              remote_pressed_keys_.contains(KeycodeConverter::kUsbRightCtrl);
    const bool alt_or_meta_pressed = remote_pressed_keys_.contains(KeycodeConverter::kUsbLeftAlt) ||
                                     remote_pressed_keys_.contains(KeycodeConverter::kUsbRightAlt) ||
                                     remote_pressed_keys_.contains(KeycodeConverter::kUsbLeftMeta) ||
                                     remote_pressed_keys_.contains(KeycodeConverter::kUsbRightMeta);

    if (alt_or_meta_pressed && !ctrl_pressed)
    {
        LOG(INFO) << "Alt or Meta is released without Ctrl, Ctrl is pressed and released first";

        key_event.set_usb_keycode(KeycodeConverter::kUsbLeftCtrl);
        key_event.set_flags(flags | proto::input::KeyEvent::PRESSED);
        emit sig_keyEvent(key_event);

        key_event.set_flags(flags);
        emit sig_keyEvent(key_event);
    }

    key_event.set_flags(flags);

    auto it = remote_pressed_keys_.begin();
    while (it != remote_pressed_keys_.end())
    {
        key_event.set_usb_keycode(*it);
        emit sig_keyEvent(key_event);
        it = remote_pressed_keys_.erase(it);
    }
}
