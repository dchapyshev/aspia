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

#ifndef CLIENT_ANDROID_SESSION_STATUS_WIDGET_H
#define CLIENT_ANDROID_SESSION_STATUS_WIDGET_H

#include <QWidget>

class Button;
class SessionStatusText;

class SessionStatusWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit SessionStatusWidget(QWidget* parent = nullptr);
    ~SessionStatusWidget() final;

    // Shows the text and hides the reconnect button.
    void setText(const QString& text);
    void setReconnectVisible(bool visible);

signals:
    void sig_reconnectRequested();
    void sig_cancelRequested();

private:
    SessionStatusText* text_ = nullptr;
    Button* button_reconnect_ = nullptr;
    Button* button_cancel_ = nullptr;

    Q_DISABLE_COPY_MOVE(SessionStatusWidget)
};

#endif // CLIENT_ANDROID_SESSION_STATUS_WIDGET_H
