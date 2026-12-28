// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/copies.h"
#include "gui/core.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

static const qint64 kMost = 1000000000; // bytes in all; /tmp may be kept in memory

// Makes the folder too, as systems clean up there now and then.
QString Copies::folder()
{
    QString dir = QDir::tempPath() + "/trophy-clips";
    const auto mine = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
#ifndef Q_OS_WIN // where everybody has a temporary folder of their own
    dir += QString("-%1").arg(getuid());
#endif
    QDir().mkdir(dir, mine);
#ifndef Q_OS_WIN
    const QFileInfo f(dir);
    if (f.isSymLink() || !f.isDir() || f.ownerId() != getuid() ||
        (f.permissions() & (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                            QFile::ReadOther | QFile::WriteOther | QFile::ExeOther)))
    {
        dir = QFileInfo(recorderLogPath()).path() + "/copies"; // someone else took the name
        QDir().mkpath(dir);
        QFile::setPermissions(dir, mine);
    }
#endif
    return dir;
}

QString Copies::file(const QString &key)
{
    return folder() + '/' + key + ".mp4";
}

Copies::Copies()
{
    static int count;
    m_id = QString("%1-%2").arg(QCoreApplication::applicationPid()).arg(++count);
    if (!inUse())
        clear();
    m_lock = std::make_unique<QLockFile>(folder() + '/' + m_id + ".lock");
    m_lock->setStaleLockTime(0);
    m_lock->tryLock(100);
}

Copies::~Copies()
{
    m_lock->unlock();
    if (!inUse())
        clear();
}

// Whether somebody is there. Locks of programs that crashed do not count.
bool Copies::inUse()
{
    for (const QFileInfo &f : QDir(folder()).entryInfoList({ "*.lock" }, QDir::Files))
    {
        QLockFile l(f.filePath());
        l.setStaleLockTime(0);
        if (!l.tryLock(0))
            return true;
    }
    return false;
}

void Copies::clear()
{
    for (const QFileInfo &f : QDir(folder()).entryInfoList({ "*.mp4", "*.part" }, QDir::Files))
        QFile::remove(f.filePath());
}

QString Copies::draft(const QString &key) const
{
    return folder() + '/' + key + '-' + m_id + ".mp4";
}

QString Copies::finish(const QString &draft, const QString &key) const
{
    const QString to = file(key);
    if (cb_replace_file(draft.toUtf8(), to.toUtf8()))
        return draft; // another window may be sending the one that is there
    qint64 sum = 0;
    for (const QFileInfo &f : QDir(folder()).entryInfoList({ "*.mp4" }, QDir::Files, QDir::Time))
    {
        sum += f.size(); // newest first
        if (sum > kMost && f.fileName() != QFileInfo(to).fileName())
            QFile::remove(f.filePath());
    }
    return to;
}
