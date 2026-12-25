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

#ifndef CLIENT_DESKTOP_DESKTOP_DESKTOP_WIDGET_H
#define CLIENT_DESKTOP_DESKTOP_DESKTOP_WIDGET_H

#include <QEvent>
#include <QList>
#include <QSet>
#include <QTimer>
#include <QWidget>

#include <memory>

#include "base/desktop/shared_frame.h"
#include "common/desktop_session_constants.h"
#include "proto/desktop_video.h"

class KeyboardHook;

class DesktopWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit DesktopWidget(QWidget* parent);
    ~DesktopWidget() final;

    QSize frameSize() const;
    bool hasFrame() const;
    QImage frameImage() const;
    bool pixelPerfect() const { return pixel_perfect_; }
    void setPixelPerfect(bool enabled);
    QPoint framePosition(const QPointF& pos) const;
    void setDesktopFrame(SharedFrame frame);
    void setDesktopFrameError(proto::video::ErrorCode error_code);
    void drawDesktopFrame(const QList<QRect>& dirty_rects);
    void setCursorShape(QPixmap&& cursor_shape, const QPoint& hotspot);
    void setCursorPosition(const QPointF& relative_position);
    void setHostOs(HostOs os);

    void doMouseEvent(QEvent::Type event_type,
                      const Qt::MouseButtons& buttons,
                      const QPointF& pos,
                      const QPoint& delta = QPoint());
    void doKeyEvent(QKeyEvent* event);
    void doKeyEvent(quint32 usb_keycode, bool pressed);

    bool keyCombinationsEnabled() const { return enable_key_sequenses_; }

public slots:
    void executeKeyCombination(QKeyCombination key_sequence);

    // Enables or disables the sending of key combinations. It only affects the input received
    // from the user. Slot |executeKeySequense| can send key combinations.
    void enableKeyCombinations(bool enable);
    void enableRemoteCursorPosition(bool enable);
    void userLeftFromWindow();

signals:
    void sig_mouseEvent(const QPointF& pos, quint32 mask);
    void sig_keyEvent(quint32 usb_keycode, quint32 flags);
    void sig_textEvent(const QString& text);

protected:
    // QWidget implementation.
    bool event(QEvent* event) final;
    void paintEvent(QPaintEvent* event) final;
    void mouseMoveEvent(QMouseEvent* event) final;
    void mousePressEvent(QMouseEvent* event) final;
    void mouseReleaseEvent(QMouseEvent* event) final;
    void mouseDoubleClickEvent(QMouseEvent* event) final;
    void keyPressEvent(QKeyEvent* event) final;
    void keyReleaseEvent(QKeyEvent* event) final;
    void inputMethodEvent(QInputMethodEvent* event) final;
    void leaveEvent(QEvent *event) final;
    void focusInEvent(QFocusEvent* event) final;
    void focusOutEvent(QFocusEvent* event) final;

private slots:
    void onHookKeyEvent(quint32 usb_keycode, bool pressed, const QList<quint32>& modifiers);

private:
    void executeKeyEvent(quint32 usb_keycode, quint32 flags);
    void enableKeyHooks(bool enable);
    void releaseMouseButtons();
    void releaseKeyboardButtons();

    KeyboardHook* keyboard_hook_ = nullptr;

    QTimer* error_timer_ = nullptr;
    proto::video::ErrorCode last_error_code_ = proto::video::ERROR_CODE_OK;
    proto::video::ErrorCode current_error_code_ = proto::video::ERROR_CODE_OK;
    std::unique_ptr<QImage> error_image_;

    SharedFrame frame_;
    QImage frame_image_;
    bool pixel_perfect_ = false;

    HostOs host_os_ = HostOs::UNKNOWN;

    bool enable_key_sequenses_ = true;
    bool enable_remote_cursor_pos_ = false;

    QPixmap remote_cursor_shape_;
    QPointF remote_cursor_pos_;
    QPoint remote_cursor_hotspot_;

    QPointF prev_pos_;
    quint32 prev_mask_ = 0;

    QSet<quint32> remote_pressed_keys_;

    Q_DISABLE_COPY_MOVE(DesktopWidget)
};

#endif // CLIENT_DESKTOP_DESKTOP_DESKTOP_WIDGET_H
