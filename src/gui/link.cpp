// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/link.h"
#include "gui/core.h"

#include <QHash>
#include <QStringList>

static QHash<QString, QString> fields(const QString &text)
{
    QHash<QString, QString> f;
    for (const QString &line : text.split('\n'))
        f.insert(line.section('=', 0, 0), line.section('=', 1));
    return f;
}

static int ask(const QString &request, QString *reply)
{
    char buf[4096] = "";
    int r = cb_ipc_request(request.toUtf8().constData(), buf, sizeof buf);
    *reply = QString::fromUtf8(buf);
    return r;
}

void Link::poll()
{
    QString text;
    if (m_job)
    {
        int r = ask(QStringLiteral("job %1").arg(m_job), &text);
        if (r == 0 && text.startsWith("running "))
        {
            emit saveProgress(text.section(' ', 1, 1).toInt());
        }
        else if (r == 0 && text.startsWith("done "))
        {
            m_job = 0;
            emit saveDone(text.mid(5));
        }
        else if (r)
        {
            m_job = 0;
            emit saveFailed(r < 0 ? tr("Recording stopped. The clip is still being finished.") : text);
        }
    }

    Status s;
    int r = ask("status", &text);
    s.running = r >= 0;
    if (r == 0)
    {
        s.all = text.trimmed();
        const QHash<QString, QString> f = fields(text);
        s.buffered = f["buffered_seconds"].toDouble();
        s.megabytes = f["buffer_mb"].toDouble();
        s.seconds = f["buffer_seconds"].toInt();
        s.width = f["size"].section('x', 0, 0).toInt();
        s.height = f["size"].section('x', 1).toInt();
        s.encoder = f["encoder"];
        s.shortcut = f["shortcut"];
        s.trouble = f["trouble"];
        s.other = f["also_recording"];
        s.recording = s.width > 0;
        s.playing = f["playing"] == "1";
    }
    char finishing[1024];
    if (!cb_ipc_request_finisher("status", finishing, sizeof finishing))
    {
        const QHash<QString, QString> f = fields(QString::fromUtf8(finishing));
        s.left = f["left"].toInt();
        s.percent = f["percent"].toInt();
        s.failed = f["failed"].toInt();
        s.finished = !s.left;
    }
    emit status(s);
}

void Link::save(int seconds, int maxMb)
{
    QString text;
    int r = ask(QStringLiteral("save %1 %2").arg(seconds).arg(maxMb), &text);
    if (r == 0)
    {
        m_job = text.toInt();
        emit saveProgress(0);
    }
    else
    {
        emit saveFailed(r < 0 ? tr("Not recording") : text);
    }
}

void Link::stop()
{
    QString text;
    ask("stop", &text);
    poll();
}

void Link::reloadPools()
{
    QString text;
    ask("reload-pools", &text);
}
