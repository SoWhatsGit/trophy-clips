// SPDX-License-Identifier: GPL-3.0-or-later
// The clip from start to end, with handles around the part to keep.
#pragma once

#include <QWidget>

class Timeline : public QWidget
{
    Q_OBJECT
public:
    explicit Timeline(QWidget *parent = nullptr);
    void setLength(double seconds);
    void setPart(double start, double end); // clamped; emits partChanged
    void setPosition(double t);
    double start() const
    {
        return m_start;
    }
    double end() const
    {
        return m_end;
    }
    QSize sizeHint() const override
    {
        return { 400, 44 };
    }
    QSize minimumSizeHint() const override
    {
        return { 200, 44 };
    }
signals:
    void partChanged(double start, double end);
    void sought(double t); // the user points at this moment

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *) override
    {
        m_drag = None;
    }

private:
    enum Drag
    {
        None,
        Start,
        End,
        Head
    };
    double x(double t) const;
    double time(double x) const;
    Drag under(const QPointF &p) const;
    void drag(double x);

    double m_length = 1, m_start = 0, m_end = 1, m_at = 0;
    Drag m_drag = None;
};
