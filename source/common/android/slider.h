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

#ifndef COMMON_ANDROID_SLIDER_H
#define COMMON_ANDROID_SLIDER_H

#include <QAbstractSlider>

// This is a horizontal slider for touch screens. It takes only the touches that start on the thumb,
// because all other touches must scroll the page.
class Slider final : public QAbstractSlider
{
    Q_OBJECT

public:
    explicit Slider(QWidget* parent = nullptr);
    ~Slider() final;

    // QAbstractSlider implementation.
    QSize sizeHint() const final;
    QSize minimumSizeHint() const final;

protected:
    // QAbstractSlider implementation.
    bool event(QEvent* event) final;
    void paintEvent(QPaintEvent* event) final;
    void mousePressEvent(QMouseEvent* event) final;
    void mouseMoveEvent(QMouseEvent* event) final;
    void mouseReleaseEvent(QMouseEvent* event) final;

private:
    QPointF thumbCenter() const;
    bool isThumbHit(const QPointF& pos) const;
    int positionAt(double x) const;
    void startDrag(const QPointF& pos);
    void moveDrag(const QPointF& pos);

    int touch_id_ = -1;
    double drag_offset_ = 0.0;

    Q_DISABLE_COPY_MOVE(Slider)
};

#endif // COMMON_ANDROID_SLIDER_H
