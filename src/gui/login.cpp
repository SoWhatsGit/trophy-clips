// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/core.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>

#ifdef Q_OS_WIN

static QSettings runKey()
{
    return QSettings("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                     QSettings::NativeFormat);
}

bool startsAtLogin()
{
    return runKey().contains("Trophy");
}

bool setStartsAtLogin(bool on)
{
    QSettings k = runKey();
    if (on)
        k.setValue("Trophy", '"' + QDir::toNativeSeparators(QCoreApplication::applicationFilePath()) +
                                 "\" --background");
    else
        k.remove("Trophy");
    k.sync();
    return k.status() == QSettings::NoError;
}

#else

static QString autostartFile()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
           "/autostart/trophy-clips.desktop";
}

bool startsAtLogin()
{
    return QFile::exists(autostartFile());
}

bool setStartsAtLogin(bool on)
{
    QString path = autostartFile();
    if (!on)
        return QFile::remove(path);
    // Quoted twice: for the command line, and for the file format.
    QString exe;
    for (QChar c : QCoreApplication::applicationFilePath())
    {
        if (QStringLiteral("\"`$\\").contains(c))
            exe += "\\\\";
        exe += c == '%' ? QStringLiteral("%%") : QString(c);
    }
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    QByteArray text = "[Desktop Entry]\nType=Application\nName=Trophy\nIcon=trophy-clips\n"
                      "Exec=\"" +
                      exe.toUtf8() + "\" --background\n";
    return f.open(QIODevice::WriteOnly) && f.write(text) == text.size() && f.flush();
}

#endif
