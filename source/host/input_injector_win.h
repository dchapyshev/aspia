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

#ifndef HOST_INPUT_INJECTOR_WIN_H
#define HOST_INPUT_INJECTOR_WIN_H

#include <QQueue>
#include <QSet>

#include "base/win/scoped_thread_desktop.h"
#include "host/input_injector.h"
#include "host/win/touch_injector.h"
#include "proto/desktop_input.h"

class QTimer;

class InputInjectorWin final : public InputInjector
{
    Q_OBJECT

public:
    explicit InputInjectorWin(QObject* parent = nullptr);
    ~InputInjectorWin() final;

    // InputInjector implementation.
    void setScreenInfo(const QSize& desktop_size, const QPoint& screen_offset) final;
    void setBlockInput(bool enable) final;
    void injectKeyEvent(const proto::input::KeyEvent& event) final;
    void injectTextEvent(const proto::input::TextEvent& event) final;
    void injectMouseEvent(const proto::input::MouseEvent& event) final;
    void injectTouchEvent(const proto::input::TouchEvent& event) final;
    void releaseAllInput() final;

private slots:
    void onTextTimer();

private:
    // Text that is being typed, or a key event that waits behind it when |text| is empty.
    struct PendingInput
    {
        QString text;
        proto::input::KeyEvent key;
    };

    void injectKey(const proto::input::KeyEvent& event);
    void switchToInputDesktop();
    bool isCtrlAndAltPressed();
    void setBlockInputImpl(bool enable);

    ScopedThreadDesktop desktop_;

    bool block_input_ = false;
    QSet<quint32> pressed_keys_;

    QPoint screen_offset_;
    QSize desktop_size_;
    QPoint last_mouse_pos_;
    quint32 last_mouse_mask_ = 0;

    std::unique_ptr<TouchInjector> touch_injector_;

    QTimer* text_timer_ = nullptr;
    QQueue<PendingInput> pending_input_;

    Q_DISABLE_COPY_MOVE(InputInjectorWin)
};

#endif // HOST_INPUT_INJECTOR_WIN_H
