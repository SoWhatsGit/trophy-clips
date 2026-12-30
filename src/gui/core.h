// SPDX-License-Identifier: GPL-3.0-or-later
// The C parts the GUI shares with the recorder: settings, pools and the socket.
#pragma once

extern "C"
{
#include "core/config.h"
#include "core/diary.h"
#include "core/hotkey.h"
#include "core/ipc.h"
#include "core/name.h"
#include "core/os.h"
#include "core/pool.h"
#include "core/trial.h"
}

#include <QString>

// Copies text into a fixed C buffer, cutting it at a whole character.
template <size_t N> void setText(char (&out)[N], const QString &s)
{
    QString t = s.trimmed();
    while (size_t(t.toUtf8().size()) >= N)
        t.chop(1);
    qstrncpy(out, t.toUtf8().constData(), N);
}

QString configPath();
QString recorderLogPath();
QString recorderProgram(); // TROPHY_RECORDER, for tests, is another one
// What somebody who helps needs to know, without names. window: what it shows; recorder: what
// that tells of itself
QString problemReport(const QString &window = QString(), const QString &recorder = QString());
void showInFolder(const QString &file);
QString saveReport(const QString &text, const QString &dir, QString *error); // the file's path, or empty
QString withoutNames(QString text, const QString &home, const QString &user);
QString shareProgram(); // empty: not installed
QString revealPath();   // when this file appears, the window shows itself
QString quitPath();     // and with this one it stops recording and quits
// Starting with the session, already recording, with only the tray icon.
bool startsAtLogin();
bool setStartsAtLogin(bool on);
