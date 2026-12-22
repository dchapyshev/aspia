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

#include "client/desktop/status_overlay.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

#include "base/logging.h"
#include "common/gui_application.h"

//--------------------------------------------------------------------------------------------------
StatusOverlay::StatusOverlay(QWidget* parent)
    : QWidget(parent)
{
    CHECK(parent);

    setAutoFillBackground(true);

    icon_label_ = new QLabel(this);

    message_label_ = new QLabel(this);
    message_label_->setAlignment(Qt::AlignCenter);
    message_label_->setWordWrap(true);

    busy_bar_ = new QProgressBar(this);
    busy_bar_->setRange(0, 0);
    busy_bar_->setTextVisible(false);
    busy_bar_->setFixedWidth(240);

    reconnect_button_ = new QPushButton(tr("Reconnect"), this);
    connect(reconnect_button_, &QPushButton::clicked, this, &StatusOverlay::sig_reconnectRequested);

    close_button_ = new QPushButton(tr("Close"), this);
    connect(close_button_, &QPushButton::clicked, this, &StatusOverlay::sig_closeRequested);

    QHBoxLayout* buttons_layout = new QHBoxLayout();
    buttons_layout->addStretch();
    buttons_layout->addWidget(reconnect_button_);
    buttons_layout->addWidget(close_button_);
    buttons_layout->addStretch();

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    layout->addStretch();
    layout->addWidget(icon_label_, 0, Qt::AlignHCenter);
    layout->addWidget(message_label_);
    layout->addWidget(busy_bar_, 0, Qt::AlignHCenter);
    layout->addLayout(buttons_layout);
    layout->addStretch();

    // Track the parent to always cover it entirely and stay on top of siblings created later.
    parent->installEventFilter(this);
    setGeometry(parent->rect());
}

//--------------------------------------------------------------------------------------------------
StatusOverlay::~StatusOverlay() = default;

//--------------------------------------------------------------------------------------------------
void StatusOverlay::setProgress(const QString& message)
{
    reconnect_button_->hide();
    showMessage(message, true);
}

//--------------------------------------------------------------------------------------------------
void StatusOverlay::setError(const QString& message, bool can_reconnect)
{
    reconnect_button_->setVisible(can_reconnect);
    showMessage(message, false);
}

//--------------------------------------------------------------------------------------------------
QString StatusOverlay::message() const
{
    return message_label_->text();
}

//--------------------------------------------------------------------------------------------------
bool StatusOverlay::isBusy() const
{
    return !busy_bar_->isHidden();
}

//--------------------------------------------------------------------------------------------------
bool StatusOverlay::eventFilter(QObject* object, QEvent* event)
{
    if (object == parentWidget())
    {
        if (event->type() == QEvent::Resize)
            setGeometry(parentWidget()->rect());
        else if (event->type() == QEvent::Show)
            raise();
    }

    return QWidget::eventFilter(object, event);
}

//--------------------------------------------------------------------------------------------------
void StatusOverlay::showMessage(const QString& message, bool busy)
{
    icon_label_->setPixmap(GuiApplication::svgPixmap(
        busy ? ":/img/connected.svg" : ":/img/disconnect.svg", QSize(128, 128)));
    message_label_->setText(message);
    busy_bar_->setVisible(busy);
    show();
    raise();
}
