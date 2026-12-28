// SPDX-License-Identifier: GPL-3.0-or-later
// Sends a file to Catbox or, if it is too large for that, to Litterbox. Both
// take uploads from programs and need no account.
#pragma once

#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPair>

class QNetworkReply;

struct Host {
    const char *name;
    int days; // how long it keeps files; 0: as long as people watch them
    const char *url;
    QList<QPair<QByteArray, QByteArray>> fields;
    qint64 maxBytes; // a little under what the host takes
};

const Host &hostFor(qint64 bytes);
// Discord no longer plays plain links to these hosts, but does play them through
// a page that names the video. Only for Discord: a browser shows no video there.
QString discordLink(const QString &link, int width, int height);
qint64 largestUpload();
// How large a copy of a clip may become. Under Catbox's limit wherever that looks
// good enough: it keeps files, and Litterbox may refuse them.
qint64 uploadLimit(qint64 clipBytes, double seconds, int width, int height, double fps);

class Upload : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~Upload() override { cancel(); }
    void start(const Host &host, const QString &file);
    void check(const QString &link);
    void cancel();
signals:
    void checked(bool gone); // only if the host says so; it may also not answer
    void progress(int percent);
    void done(const QString &link);
    void failed(const QString &why);

private:
    void finish();
    QNetworkAccessManager m_net;
    QNetworkReply *m_reply = nullptr;
    const Host *m_host = nullptr;
};
