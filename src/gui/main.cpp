// The GUI: a window and a tray icon in front of `clipbuf run`, which is a
// separate program and keeps going without this one.
#include "gui/core.h"
#include "gui/window.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QMessageBox>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName("clipbuf");
    app.setDesktopFileName("clipbuf");
    app.setQuitOnLastWindowClosed(false);

    QString dir = QFileInfo(recorderLogPath()).path();
    QDir().mkpath(dir);
    QLockFile lock(dir + "/gui.lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(100) && lock.error() == QLockFile::LockFailedError) {
        QMessageBox::information(nullptr, "clipbuf", QObject::tr("clipbuf is already open. Look for its icon in the system tray."));
        return 0;
    }
    Window w;
    w.show();
    return app.exec();
}
