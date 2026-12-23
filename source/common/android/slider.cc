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

#include "common/android/slider.h"

#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QTouchEvent>

#include "common/android/controls.h"

namespace {

constexpr int kTrackHeight = 4;
constexpr int kThumbSize = 20;
constexpr int kStateLayerSize = 32;
constexpr int kMinTargetSize = 40;
constexpr int kSideMargin = kStateLayerSize / 2;
constexpr int kPreferredWidth = 200;
constexpr double kDisabledOpacity = 0.38;

} // namespace

//--------------------------------------------------------------------------------------------------
Slider::Slider(QWidget* parent)
    : QAbstractSlider(parent)
{
    setAttribute(Qt::WA_AcceptTouchEvents);
    setOrientation(Qt::Horizontal);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

//--------------------------------------------------------------------------------------------------
Slider::~Slider() = default;

//--------------------------------------------------------------------------------------------------
QSize Slider::sizeHint() const
{
    return QSize(kPreferredWidth, kMinTargetSize);
}

//--------------------------------------------------------------------------------------------------
QSize Slider::minimumSizeHint() const
{
    return QSize(kMinTargetSize * 2, kMinTargetSize);
}

//--------------------------------------------------------------------------------------------------
bool Slider::event(QEvent* event)
{
    switch (event->type())
    {
        case QEvent::TouchBegin:
        {
            const QEventPoint& point = static_cast<QTouchEvent*>(event)->points().first();
            const QPointF pos = mapFromGlobal(point.globalPosition());
            if (!isEnabled() || !isThumbHit(pos))
            {
                event->ignore();
                return false;
            }

            touch_id_ = point.id();
            startDrag(pos);
            return true;
        }

        case QEvent::TouchUpdate:
        case QEvent::TouchEnd:
        {
            const QList<QEventPoint>& points = static_cast<QTouchEvent*>(event)->points();
            for (const QEventPoint& point : points)
            {
                if (point.id() != touch_id_)
                    continue;

                moveDrag(mapFromGlobal(point.globalPosition()));
                if (point.state() == QEventPoint::Released)
                {
                    touch_id_ = -1;
                    setSliderDown(false);
                    update();
                }
                break;
            }
            return true;
        }

        case QEvent::TouchCancel:
            touch_id_ = -1;
            setSliderDown(false);
            update();
            return true;

        default:
            return QAbstractSlider::event(event);
    }
}

//--------------------------------------------------------------------------------------------------
void Slider::paintEvent(QPaintEvent* /* event */)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);

    if (!isEnabled())
        painter.setOpacity(kDisabledOpacity);

    const QColor accent = Controls::accentColor();
    const QPointF center = thumbCenter();

    QRectF track(kSideMargin, center.y() - kTrackHeight / 2.0, width() - kSideMargin * 2, kTrackHeight);
    painter.setBrush(Controls::blend(palette().color(QPalette::Window), accent, 0.3));
    painter.drawRoundedRect(track, kTrackHeight / 2.0, kTrackHeight / 2.0);

    if (layoutDirection() == Qt::RightToLeft)
        track.setLeft(center.x());
    else
        track.setRight(center.x());

    painter.setBrush(accent);
    painter.drawRoundedRect(track, kTrackHeight / 2.0, kTrackHeight / 2.0);

    if (isSliderDown())
    {
        QColor layer = accent;
        layer.setAlphaF(0.12);

        painter.setBrush(layer);
        painter.drawEllipse(center, kStateLayerSize / 2.0, kStateLayerSize / 2.0);
    }

    painter.setBrush(accent);
    painter.drawEllipse(center, kThumbSize / 2.0, kThumbSize / 2.0);
}

//--------------------------------------------------------------------------------------------------
void Slider::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && isThumbHit(event->position()))
        startDrag(event->position());
}

//--------------------------------------------------------------------------------------------------
void Slider::mouseMoveEvent(QMouseEvent* event)
{
    if (isSliderDown())
        moveDrag(event->position());
}

//--------------------------------------------------------------------------------------------------
void Slider::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;

    if (isSliderDown())
    {
        setSliderDown(false);
        update();
    }
    else if (rect().contains(event->position().toPoint()))
    {
        setSliderPosition(positionAt(event->position().x()));
    }
}

//--------------------------------------------------------------------------------------------------
QPointF Slider::thumbCenter() const
{
    const int offset = QStyle::sliderPositionFromValue(minimum(), maximum(), sliderPosition(),
        width() - kSideMargin * 2, layoutDirection() == Qt::RightToLeft);
    return QPointF(kSideMargin + offset, height() / 2.0);
}

//--------------------------------------------------------------------------------------------------
bool Slider::isThumbHit(const QPointF& pos) const
{
    return qAbs(pos.x() - thumbCenter().x()) <= kMinTargetSize / 2.0;
}

//--------------------------------------------------------------------------------------------------
int Slider::positionAt(double x) const
{
    return QStyle::sliderValueFromPosition(minimum(), maximum(), qRound(x) - kSideMargin,
        width() - kSideMargin * 2, layoutDirection() == Qt::RightToLeft);
}

//--------------------------------------------------------------------------------------------------
void Slider::startDrag(const QPointF& pos)
{
    drag_offset_ = pos.x() - thumbCenter().x();
    setSliderDown(true);
    update();
}

//--------------------------------------------------------------------------------------------------
void Slider::moveDrag(const QPointF& pos)
{
    setSliderPosition(positionAt(pos.x() - drag_offset_));
}
