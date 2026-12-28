// SPDX-License-Identifier: GPL-3.0-or-later
// What people send when something is wrong. Most of them are not technical, so it is one
// text to paste, with everything in it but nothing that says who they are.
#include "gui/core.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSysInfo>

QString withoutNames(QString text, const QString &home, const QString &user)
{
    // Folders, however their slashes are written. The user's name may be in others too.
    if (home.size() > 1)
    {
        QStringList parts;
        for (const QString &p : QDir::fromNativeSeparators(home).split('/'))
            parts << QRegularExpression::escape(p);
        text.replace(QRegularExpression(parts.join("[/\\\\]+"), QRegularExpression::CaseInsensitiveOption), "~");
    }
    if (user.size() > 1)
        text.replace(QRegularExpression("(?<![\\w])" + QRegularExpression::escape(user) + "(?![\\w])",
                                        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption),
                     "(name)");
    return text;
}

static QStringList lines(const QString &path, int last)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QStringList l = QString::fromUtf8(f.readAll()).remove('\r').trimmed().split('\n', Qt::SkipEmptyParts);
    return l.mid(qMax(0, int(l.size()) - last));
}

QString problemReport()
{
    char path[600], trial[6000];
    cb_trial_path(path, sizeof path);
    cb_trial_report(path, trial, sizeof trial);
    QString log = recorderLogPath();
    QStringList out;
    out << "Trophy " TROPHY_VERSION ", " + QSysInfo::prettyProductName() + " (" + QSysInfo::kernelVersion() + ")";
    if (*trial)
        out << QString::fromUtf8(trial).trimmed();
    QStringList settings = lines(configPath(), 100);
    settings.removeIf([](const QString &l)
    {
        return l.startsWith('#') || l.startsWith("dir =");
    });
    out << "" << "Settings: " + (settings.isEmpty() ? "none of their own" : settings.join("; "));
    out << "" << "Recorder:" << lines(log, 40);
    QStringList before = lines(QFileInfo(log).path() + "/recorder-before.log", 15);
    if (!before.isEmpty())
        out << "" << "The time before:" << before;
    return withoutNames(out.join('\n'), QDir::homePath(), QFileInfo(QDir::homePath()).fileName()) + '\n';
}
