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

#include "common/desktop/chat_incoming_message.h"

#include <QDateTime>
#include <QLocale>

#include "common/gui_application.h"
#include "common/desktop/formatter.h"
#include "common/desktop/ui_chat_incoming_message.h"

//--------------------------------------------------------------------------------------------------
ChatIncomingMessage::ChatIncomingMessage(QWidget* parent)
    : ChatMessage(ChatMessage::Direction::INCOMING, parent),
      ui(std::make_unique<Ui::ChatIncomingMessage>())
{
    ui->setupUi(this);
    ui->label_icon->setPixmap(GuiApplication::svgPixmap(":/img/user.svg", QSize(24, 24)));
    applyStyles(palette());
}

//--------------------------------------------------------------------------------------------------
ChatIncomingMessage::~ChatIncomingMessage() = default;

//--------------------------------------------------------------------------------------------------
void ChatIncomingMessage::setSource(const QString& source)
{
    ui->label_source->setText(source);
}

//--------------------------------------------------------------------------------------------------
QString ChatIncomingMessage::source() const
{
    return ui->label_source->text();
}

//--------------------------------------------------------------------------------------------------
void ChatIncomingMessage::setMessageText(const QString& text)
{
    ui->label_message->setText(text);

    QDateTime date_time = QDateTime::fromSecsSinceEpoch(timestamp());
    ui->label_time->setText(QLocale::system().toString(date_time.time(), "HH:mm:ss"));
    ui->label_time->setToolTip(Formatter::fullTimeToString(timestamp()));
}

//--------------------------------------------------------------------------------------------------
QString ChatIncomingMessage::messageText() const
{
    return ui->label_message->text();
}

//--------------------------------------------------------------------------------------------------
QString ChatIncomingMessage::messageTime() const
{
    return ui->label_time->text();
}

//--------------------------------------------------------------------------------------------------
void ChatIncomingMessage::applyStyles(const QPalette& palette)
{
    const QColor bubble = bubbleColor(palette, 5);
    const QColor& text = palette.color(QPalette::Text);

    ui->widget_message->setStyleSheet(QString(
        "#widget_message { background-color: %1; border: 1px solid %1; border-radius: 3px; }")
        .arg(bubble.name(QColor::HexArgb)));

    ui->label_message->setStyleSheet(QString(
        "#label_message { color: %1; font-family: Verdana; }")
        .arg(text.name(QColor::HexArgb)));
}
