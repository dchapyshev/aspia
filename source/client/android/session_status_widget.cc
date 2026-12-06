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

#include "client/android/session_status_widget.h"

#include <QHBoxLayout>
#include <QPainter>
#include <QVBoxLayout>

#include "common/android/button.h"
#include "common/android/controls.h"

namespace {

constexpr int kHorizontalMargin = 24;
constexpr int kTextSpacing = 16;
constexpr int kButtonSpacing = 8;
constexpr int kTextHintWidth = 300;

} // namespace

// Centered word-wrapped text. QLabel reports a wrong wrapped height at a high pixel ratio, so the
// height is measured with the font metrics.
class SessionStatusText final : public QWidget
{
public:
    explicit SessionStatusText(QWidget* parent)
        : QWidget(parent)
    {
        setFont(Controls::scaledFont(font(), Controls::kFontScale));
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    void setText(const QString& text)
    {
        text_ = text;
        updateHeight();
        update();
    }

    QSize sizeHint() const final
    {
        return QSize(kTextHintWidth, textHeight(width() > 0 ? width() : kTextHintWidth));
    }

protected:
    // QWidget implementation.
    void resizeEvent(QResizeEvent* /* event */) final
    {
        updateHeight();
    }

    void paintEvent(QPaintEvent* /* event */) final
    {
        QPainter painter(this);
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(rect(), Qt::TextWordWrap | Qt::AlignHCenter | Qt::AlignTop, text_);
    }

private:
    int textHeight(int width) const
    {
        return fontMetrics().boundingRect(
            QRect(0, 0, width, 0), Qt::TextWordWrap | Qt::AlignHCenter, text_).height();
    }

    void updateHeight()
    {
        // The real width is known only once laid out, so the wrapped height is pinned for it.
        const int height = textHeight(width() > 0 ? width() : kTextHintWidth);
        if (height == height_)
            return;

        height_ = height;
        setFixedHeight(height);
    }

    QString text_;
    int height_ = 0;
};

//--------------------------------------------------------------------------------------------------
SessionStatusWidget::SessionStatusWidget(QWidget* parent)
    : QWidget(parent),
      text_(new SessionStatusText(this)),
      button_reconnect_(new Button(tr("Reconnect"), Button::Role::FILLED, this)),
      button_cancel_(new Button(tr("Cancel"), Button::Role::OUTLINED, this))
{
    button_reconnect_->hide();

    connect(button_reconnect_, &Button::clicked, this, &SessionStatusWidget::sig_reconnectRequested);
    connect(button_cancel_, &Button::clicked, this, &SessionStatusWidget::sig_cancelRequested);

    QHBoxLayout* buttons_layout = new QHBoxLayout();
    buttons_layout->setSpacing(kButtonSpacing);
    buttons_layout->addStretch();
    buttons_layout->addWidget(button_cancel_);
    buttons_layout->addWidget(button_reconnect_);
    buttons_layout->addStretch();

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(kHorizontalMargin, 0, kHorizontalMargin, 0);
    layout->setSpacing(kTextSpacing);
    layout->addStretch();
    layout->addWidget(text_);
    layout->addLayout(buttons_layout);
    layout->addStretch();
}

//--------------------------------------------------------------------------------------------------
SessionStatusWidget::~SessionStatusWidget() = default;

//--------------------------------------------------------------------------------------------------
void SessionStatusWidget::setText(const QString& text)
{
    text_->setText(text);
    button_reconnect_->hide();
}

//--------------------------------------------------------------------------------------------------
void SessionStatusWidget::setReconnectVisible(bool visible)
{
    button_reconnect_->setVisible(visible);
}
