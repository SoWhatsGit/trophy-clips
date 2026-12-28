// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/timeline.h"

#include <QMouseEvent>
#include <QPainter>

static const double kMargin = 12, kShortest = .1;

Timeline::Timeline(QWidget *parent) : QWidget(parent)
{
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

double Timeline::x(double t) const
{
    return kMargin + t / m_length * (width() - 2 * kMargin);
}

double Timeline::time(double x) const
{
    return qBound(0., (x - kMargin) / qMax(1., width() - 2 * kMargin) * m_length, m_length);
}

void Timeline::setLength(double seconds)
{
    m_length = qMax(seconds, kShortest);
    m_at = 0;
    setPart(0, m_length);
}

void Timeline::setPart(double start, double end)
{
    m_start = qBound(0., start, m_length - kShortest);
    m_end = qBound(m_start + kShortest, end, m_length);
    update();
    emit partChanged(m_start, m_end);
}

void Timeline::setPosition(double t)
{
    m_at = qBound(0., t, m_length);
    update();
}

void Timeline::paintEvent(QPaintEvent *)
{
    QPainter g(this);
    g.setRenderHint(QPainter::Antialiasing);
    const double top = 8, h = height() - 16, a = x(m_start), b = x(m_end);
    QColor on = palette().color(QPalette::Highlight), off = palette().color(QPalette::Mid);
    g.setPen(Qt::NoPen);
    g.setBrush(off);
    g.drawRoundedRect(QRectF(kMargin, top + h * .3, width() - 2 * kMargin, h * .4), 3, 3);
    QColor part = on;
    part.setAlpha(120);
    g.setBrush(part);
    g.drawRect(QRectF(a, top, b - a, h));
    g.setBrush(on);
    g.drawRoundedRect(QRectF(a - 8, top, 8, h), 3, 3);
    g.drawRoundedRect(QRectF(b, top, 8, h), 3, 3);
    g.setBrush(palette().color(QPalette::WindowText));
    g.drawRect(QRectF(x(m_at) - 1, 2, 2, height() - 4));
}

Timeline::Drag Timeline::under(const QPointF &p) const
{
    double a = x(m_start) - 4, b = x(m_end) + 4;
    double da = qAbs(p.x() - a), db = qAbs(p.x() - b);
    if (qMin(da, db) > 8)
        return Head;
    return da < db ? Start : End;
}

void Timeline::drag(double px)
{
    if (m_drag == Head)
    {
        m_at = time(px);
        update();
        emit sought(m_at);
    }
    else if (m_drag == Start)
    {
        setPart(qMin(time(px + 4), m_end - kShortest), m_end);
        emit sought(m_start);
    }
    else if (m_drag == End)
    {
        setPart(m_start, qMax(time(px - 4), m_start + kShortest));
        emit sought(m_end);
    }
}

void Timeline::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return;
    m_drag = under(e->position());
    if (m_drag == Head)
        drag(e->position().x());
}

void Timeline::mouseMoveEvent(QMouseEvent *e)
{
    if (m_drag != None)
        drag(e->position().x());
    else
        setCursor(under(e->position()) == Head ? Qt::ArrowCursor : Qt::SizeHorCursor);
}
