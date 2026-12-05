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

#ifndef HOST_ANDROID_ROUTER_SETTINGS_WIDGET_H
#define HOST_ANDROID_ROUTER_SETTINGS_WIDGET_H

#include "common/android/scroll_area.h"

class LineEdit;
class Switch;
class TextArea;

class RouterSettingsWidget final : public ScrollArea
{
    Q_OBJECT

public:
    explicit RouterSettingsWidget(QWidget* parent = nullptr);
    ~RouterSettingsWidget() final;

    void load();
    void save();

signals:
    void sig_saved();

private:
    Switch* enable_ = nullptr;
    LineEdit* address_ = nullptr;
    TextArea* public_key_ = nullptr;

    Q_DISABLE_COPY_MOVE(RouterSettingsWidget)
};

#endif // HOST_ANDROID_ROUTER_SETTINGS_WIDGET_H
