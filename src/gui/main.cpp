// SPDX-License-Identifier: GPL-3.0-or-later
// The GUI: a window and a tray icon in front of `trophy-clips run`, which is a
// separate program and keeps going without this one.
#include "gui/copies.h"
#include "gui/core.h"
#include "gui/window.h"
#ifdef Q_OS_WIN
#include "gui/update.h"
#endif

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName("trophy-clips");
    app.setDesktopFileName("trophy-clips");
    app.setQuitOnLastWindowClosed(false);

    QString dir = QFileInfo(recorderLogPath()).path();
    QDir().mkpath(dir);
    QLockFile lock(dir + "/gui.lock");
    lock.setStaleLockTime(0);
    if (app.arguments().contains("--idle"))
    { // for the installer of an update: whether Trophy neither records nor finishes clips
        char reply[2048];
        return cb_ipc_request("status", reply, sizeof reply) >= 0 || cb_ipc_request_finisher("status", reply, sizeof reply) >= 0;
    }
    if (app.arguments().contains("--quit"))
    { // for the installer
        char reply[64];
        if (!lock.tryLock(100))
        {
            QFile f(quitPath());
            if (!f.open(QIODevice::WriteOnly))
                return 1;
            f.close();
            if (!lock.tryLock(15000))
                return 1;
        }
        QFile::remove(quitPath());
        if (cb_ipc_request("leave", reply, sizeof reply) > 0) // without a window
            cb_ipc_request("stop", reply, sizeof reply);      // it is older than this program
        // And who finishes clips: they are on the drive for the next time. There may be several,
        // of which only one listens.
        for (int silent = 0, n = 0; silent < 6 && n < 60; n++, cb_sleep_ms(250))
            silent = cb_ipc_request_finisher("leave", reply, sizeof reply) < 0 ? silent + 1 : 0;
        return 0;
    }
    if (!lock.tryLock(100) && lock.error() == QLockFile::LockFailedError)
    {
        QFile f(revealPath()); // the one that is open shows itself
        if (!f.open(QIODevice::WriteOnly))
            qWarning("Trophy is already open");
        return 0;
    }
    QFile::remove(revealPath());
    QFile::remove(quitPath());
    cb_diary_open("window", false);
    LOGN("Trophy " TROPHY_VERSION " opens%s", app.arguments().contains("--background") ? " in the tray" : "");
    const bool background = app.arguments().contains("--background");
#ifdef Q_OS_WIN
    // The best moment there is: nothing is recorded yet.
    if (Updater().installAtStart(background))
        return 0; // the installer starts the new version
#endif
    Copies copies; // keeps them until Trophy quits
    Window w;
    if (background)
        w.startOrStop();
    else
        w.show();
    int r = app.exec();
    LOGN("Trophy closes");
    return r;
}
