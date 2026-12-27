// SPDX-License-Identifier: GPL-3.0-or-later
// trophy-clips-share [clip]
#include "share/window.h"

#include <QApplication>
#include <QDir>
#include <QIcon>
#include <QTimer>
#include <QUrl>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName("trophy-clips");
    app.setDesktopFileName("trophy-clips-share");
    app.setWindowIcon(QIcon::fromTheme("trophy-clips"));
    ShareWindow w;
    w.show();
    QStringList args = app.arguments().mid(1);
    if (args.isEmpty())
        QTimer::singleShot(0, &w, &ShareWindow::choose);
    else
        w.open(QUrl::fromUserInput(args[0], QDir::currentPath(), QUrl::AssumeLocalFile).toLocalFile());
    return app.exec();
}
