// SPDX-License-Identifier: GPL-3.0-or-later
// Sends a file to Catbox (catbox.moe), which takes uploads from programs, needs no
// account and keeps files as long as people watch them.
#pragma once

#include <QNetworkAccessManager>
#include <QObject>

class QNetworkReply;

// Discord no longer plays plain links to Catbox, but does play them through
// a page that names the video. Only for Discord: a browser shows no video there.
QString discordLink(const QString &link, int width, int height);
// A little under the 200 MB that Catbox takes. Every copy is made to fit.
inline constexpr qint64 kLargestUpload = 199000000;
// Whether a part of a clip has to lose so much for that that it shows.
bool suffers(qint64 partBytes, double seconds, int width, int height, double fps);

class Upload : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    ~Upload() override
    {
        cancel();
    }
    void start(const QString &file); // an MP4 of ours, which gets a little longer
    void check(const QString &link); // whether it still leads to anything
    void cancel();
signals:
    void checked(bool gone); // only if the host says so; it may also not answer
    void progress(int percent);
    void done(const QString &link);
    void failed(const QString &why);

private:
    void finish();
    void verify(const QString &link);
    void ask(const QString &link);
    QNetworkAccessManager m_net;
    QNetworkReply *m_reply = nullptr;
    qint64 m_size = 0; // of the file that is sent
};
