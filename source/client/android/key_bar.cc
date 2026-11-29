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

#include "client/android/key_bar.h"

#include <QHBoxLayout>
#include <QPalette>

#include <utility>

#include "common/keycode_converter.h"
#include "common/android/button.h"
#include "common/android/controls.h"
#include "common/android/scroll_area.h"

namespace {

// Compact height for the bar keys. Smaller than the shared Button height to keep this auxiliary bar
// from eating too much screen above the on-screen keyboard.
constexpr int kKeyHeight = 32;

} // namespace

//--------------------------------------------------------------------------------------------------
KeyBar::KeyBar(QWidget* parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::NoFocus);
    setAutoFillBackground(true);

    QPalette pal = palette();
    pal.setColor(QPalette::Window, Controls::surfaceColor());
    setPalette(pal);

    ScrollArea* scroll = new ScrollArea(this);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->setWidgetResizable(true);

    QWidget* content = new QWidget(scroll);
    content->setFocusPolicy(Qt::NoFocus);

    QHBoxLayout* row = new QHBoxLayout(content);
    row->setContentsMargins(8, 3, 8, 3);
    row->setSpacing(4);
    row->setSizeConstraint(QLayout::SetMinimumSize);

    addSpecialKey(row, "Esc", KeycodeConverter::kUsbEscape);
    addSpecialKey(row, "Tab", KeycodeConverter::kUsbTab);
    addModifier(row, "Ctrl", KeycodeConverter::kUsbLeftCtrl);
    addModifier(row, "Alt", KeycodeConverter::kUsbLeftAlt);
    addModifier(row, "Shift", KeycodeConverter::kUsbLeftShift);
    addModifier(row, "Win", KeycodeConverter::kUsbLeftMeta);
    addSpecialKey(row, "Left", KeycodeConverter::kUsbLeft);
    addSpecialKey(row, "Up", KeycodeConverter::kUsbUp);
    addSpecialKey(row, "Down", KeycodeConverter::kUsbDown);
    addSpecialKey(row, "Right", KeycodeConverter::kUsbRight);
    addSpecialKey(row, "Home", KeycodeConverter::kUsbHome);
    addSpecialKey(row, "End", KeycodeConverter::kUsbEnd);
    addSpecialKey(row, "PgUp", KeycodeConverter::kUsbPageUp);
    addSpecialKey(row, "PgDn", KeycodeConverter::kUsbPageDown);
    addSpecialKey(row, "Del", KeycodeConverter::kUsbDelete);

    scroll->setWidget(content);

    QHBoxLayout* main_layout = new QHBoxLayout(this);
    main_layout->setContentsMargins(0, 0, 0, 0);
    main_layout->addWidget(scroll);

    setFixedHeight(content->sizeHint().height());
}

//--------------------------------------------------------------------------------------------------
KeyBar::~KeyBar() = default;

//--------------------------------------------------------------------------------------------------
void KeyBar::clearModifiers()
{
    for (Button* button : std::as_const(modifier_buttons_))
        button->setRole(Button::Role::TEXT);
}

//--------------------------------------------------------------------------------------------------
void KeyBar::addModifier(QHBoxLayout* layout, const QString& text, quint32 usb_keycode)
{
    Button* button = new Button(text, Button::Role::TEXT, layout->parentWidget());
    button->setFocusPolicy(Qt::NoFocus);
    button->setFixedHeight(kKeyHeight);

    connect(button, &QPushButton::clicked, this, [this, button, usb_keycode]()
    {
        // The pressed (filled) state marks a sticky modifier; tapping again cancels it.
        const bool active = (button->role() != Button::Role::FILLED);
        button->setRole(active ? Button::Role::FILLED : Button::Role::TEXT);
        emit sig_modifierToggled(usb_keycode, active);
    });

    layout->addWidget(button);
    modifier_buttons_.append(button);
}

//--------------------------------------------------------------------------------------------------
void KeyBar::addSpecialKey(QHBoxLayout* layout, const QString& text, quint32 usb_keycode)
{
    Button* button = new Button(text, Button::Role::TEXT, layout->parentWidget());
    button->setFocusPolicy(Qt::NoFocus);
    button->setFixedHeight(kKeyHeight);

    connect(button, &QPushButton::clicked, this, [this, usb_keycode]()
    {
        emit sig_specialKey(usb_keycode);
    });

    layout->addWidget(button);
}
