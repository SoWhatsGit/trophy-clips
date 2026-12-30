// SPDX-License-Identifier: GPL-3.0-or-later
// Shows a file in the file manager, marked if that is possible.
#include "gui/core.h"
#ifndef _WIN32
#include "platform/linux/sdbus.h"
#endif

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QUrl>
#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shlobj.h>
#else
#include <QThread>
#endif

static void openFolder(const QString &file)
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file).path()));
}

#ifdef Q_OS_WIN
void showInFolder(const QString &file)
{
    const std::wstring path = QDir::toNativeSeparators(file).toStdWString();
    PIDLIST_ABSOLUTE item = ILCreateFromPathW(path.c_str());
    const bool shown = item && SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0));
    ILFree(item);
    if (!shown)
        openFolder(file);
}
#else
// Dolphin, Nautilus, Nemo, Thunar and others answer to this. False if nobody does.
static bool askFileManager(const QByteArray &url)
{
    sd_bus *bus = nullptr;
    int r = sd_bus_open_user(&bus);
    if (r >= 0)
        r = sd_bus_set_method_call_timeout(bus, 5000000); // it may have to start first
    if (r >= 0)
        r = sd_bus_call_method(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1",
                               "ShowItems", nullptr, nullptr, "ass", 1, url.constData(), "");
    sd_bus_flush_close_unref(bus);
    return r >= 0;
}

void showInFolder(const QString &file)
{
    const QByteArray url = QUrl::fromLocalFile(file).toEncoded();
    auto shown = std::make_shared<bool>(false);
    QThread *t = QThread::create([url, shown]
    {
        *shown = askFileManager(url);
    });
    QObject::connect(t, &QThread::finished, t, [t, shown, file]
    {
        if (!*shown)
            openFolder(file);
        t->deleteLater();
    });
    t->start();
}
#endif
