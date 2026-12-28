// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/history.h"
#include "gui/core.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>

QString Shared::key() const
{
    QString s = QString("%1 %2 %3 %4").arg(clip).arg(start).arg(end).arg(tracks);
    for (int p : volume)
        s += QString(" %1").arg(p);
    return QString::fromLatin1(
        QCryptographicHash::hash(s.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
}

bool Shared::online() const
{
    // Ten minutes, so that a link does not die on its way to someone.
    return !link.isEmpty() && (!expires || QDateTime::currentSecsSinceEpoch() < expires - 600);
}

QString History::path() { return QFileInfo(recorderLogPath()).path() + "/shared.json"; }

QString History::fingerprint(const QString &path)
{
    const qint64 part = 256 << 10;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(QByteArray::number(f.size()));
    h.addData(f.read(part));
    if (f.size() > part && f.seek(f.size() - part))
        h.addData(f.read(part));
    return QString::fromLatin1(h.result().toHex().left(32));
}

void History::load()
{
    m_list.clear();
    QFile f(path());
    if (!f.open(QIODevice::ReadOnly))
        return;
    for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).array()) {
        QJsonObject o = v.toObject();
        Shared s;
        s.clip = o["clip"].toString();
        s.name = o["name"].toString();
        s.start = o["start_ms"].toInteger();
        s.end = o["end_ms"].toInteger();
        s.tracks = unsigned(o["tracks"].toInteger());
        for (const QJsonValue &p : o["volume"].toArray())
            s.volume << qBound(0, p.toInt(100), 200);
        s.host = o["host"].toString();
        s.link = o["link"].toString();
        s.sent = o["sent"].toInteger();
        s.expires = o["expires"].toInteger();
        if (!s.clip.isEmpty())
            m_list << s;
    }
}

const Shared *History::find(const Shared &like) const
{
    for (qsizetype i = m_list.size(); i-- > 0;)
        if (m_list[i].samePart(like))
            return &m_list[i];
    return nullptr;
}

const Shared *History::latest(const QString &clip) const
{
    for (qsizetype i = m_list.size(); i-- > 0;)
        if (m_list[i].clip == clip)
            return &m_list[i];
    return nullptr;
}

void History::remember(const Shared &s)
{
    QDir().mkpath(QFileInfo(path()).path());
    QLockFile lock(path() + ".lock"); // another window may be at it
    lock.tryLock(2000);
    load();
    m_list.removeIf([&](const Shared &o) { return o.samePart(s); });
    m_list << s;
    while (m_list.size() > 500)
        m_list.removeFirst();

    QJsonArray a;
    for (const Shared &x : m_list) {
        QJsonArray volume;
        for (int p : x.volume)
            volume << p;
        a << QJsonObject{ { "clip", x.clip }, { "name", x.name }, { "start_ms", x.start },
                          { "end_ms", x.end }, { "tracks", qint64(x.tracks) }, { "volume", volume }, { "host", x.host },
                          { "link", x.link }, { "sent", x.sent }, { "expires", x.expires } };
    }
    QSaveFile f(path());
    if (!f.open(QIODevice::WriteOnly))
        return;
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner); // whoever has a link can watch
    f.write(QJsonDocument(a).toJson());
    f.commit();
}
