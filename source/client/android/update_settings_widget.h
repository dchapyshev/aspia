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

#ifndef CLIENT_ANDROID_UPDATE_SETTINGS_WIDGET_H
#define CLIENT_ANDROID_UPDATE_SETTINGS_WIDGET_H

#include "common/android/scroll_area.h"

class ComboBox;
class LineEdit;
class Switch;
class TextArea;

class UpdateSettingsWidget final : public ScrollArea
{
    Q_OBJECT

public:
    explicit UpdateSettingsWidget(QWidget* parent = nullptr);
    ~UpdateSettingsWidget() final;

    void load();
    void save();

signals:
    void sig_saved();
    void sig_checkRequested();

private:
    bool writeSettings();

    Switch* check_on_startup_ = nullptr;
    ComboBox* channel_ = nullptr;
    LineEdit* server_ = nullptr;
    TextArea* public_key_ = nullptr;

    Q_DISABLE_COPY_MOVE(UpdateSettingsWidget)
};

#endif // CLIENT_ANDROID_UPDATE_SETTINGS_WIDGET_H
