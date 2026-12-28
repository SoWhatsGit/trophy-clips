// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/upload.h"

#include <QFile>
#include <QHttpMultiPart>
#include <QNetworkReply>
#include <QUrl>

// catbox.moe/tools.php, catbox.moe/faq.php and litterbox.catbox.moe/tools.php
static const Host catbox = { "Catbox", 0, "https://catbox.moe/user/api.php",
                             { { "reqtype", "fileupload" } }, 199000000 };
static const Host litterbox = { "Litterbox", 3,
                                "https://litterbox.catbox.moe/resources/internals/api.php",
                                { { "reqtype", "fileupload" }, { "time", "72h" } }, 990000000 };

const Host &hostFor(qint64 bytes) { return bytes <= catbox.maxBytes ? catbox : litterbox; }

QString discordLink(const QString &link, int width, int height)
{
    QString s = "https://x266.mov/e/" + link;
    if (width > 0 && height > 0 && width * 9 != height * 16) // it assumes 1920x1080
        s += QString("?w=%1&h=%2").arg(width).arg(height);
    return s;
}

qint64 largestUpload() { return litterbox.maxBytes; }

qint64 uploadLimit(qint64 clipBytes, double seconds, int width, int height, double fps)
{
    // About 11 Mb/s for 1440p at 60 fps: more than two minutes of that fit.
    double decent = width * double(height) * fps * .05 / 8 * seconds;
    // From up to one and a half times that, the difference hardly shows.
    return clipBytes <= 310000000 || decent <= catbox.maxBytes ? catbox.maxBytes
                                                               : litterbox.maxBytes;
}

void Upload::start(const Host &host, const QString &path)
{
    cancel();
    auto *file = new QFile(path);
    if (!file->open(QIODevice::ReadOnly)) {
        emit failed(file->errorString());
        delete file;
        return;
    }
    auto *form = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    for (const auto &f : host.fields) {
        QHttpPart p;
        p.setRawHeader("Content-Disposition", "form-data; name=\"" + f.first + '"');
        p.setBody(f.second);
        form->append(p);
    }
    QHttpPart p;
    // Not the real name, which says when it was recorded.
    p.setRawHeader("Content-Disposition",
                   "form-data; name=\"fileToUpload\"; filename=\"clip.mp4\"");
    p.setRawHeader("Content-Type", "video/mp4");
    p.setBodyDevice(file);
    file->setParent(form);
    form->append(p);

    QByteArray test = qgetenv("TROPHY_UPLOAD_URL");
    QNetworkRequest r(QUrl(test.isEmpty() ? QString::fromLatin1(host.url) : QString::fromUtf8(test)));
    r.setHeader(QNetworkRequest::UserAgentHeader, "trophy-clips/" TROPHY_VERSION);
    r.setTransferTimeout(300000); // without any progress; some take long to store a large file
    m_host = &host;
    m_reply = m_net.post(r, form);
    form->setParent(m_reply);
    connect(m_reply, &QNetworkReply::uploadProgress, this, [this](qint64 sent, qint64 total) {
        if (total > 0)
            emit progress(int(sent * 100 / total));
    });
    connect(m_reply, &QNetworkReply::finished, this, &Upload::finish);
}

void Upload::check(const QString &link)
{
    cancel();
    QByteArray test = qgetenv("TROPHY_UPLOAD_URL");
    QNetworkRequest r(QUrl(test.isEmpty() ? link : QString::fromUtf8(test)));
    r.setHeader(QNetworkRequest::UserAgentHeader, "trophy-clips/" TROPHY_VERSION);
    r.setTransferTimeout(8000);
    // One byte, not HEAD: Catbox answers that with 200 for files it does not have.
    r.setRawHeader("Range", "bytes=0-0");
    m_reply = m_net.get(r);
    auto answered = [this] {
        int code = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        cancel(); // in case the whole file is on its way
        emit checked(code == 404 || code == 410);
    };
    connect(m_reply, &QNetworkReply::metaDataChanged, this, answered);
    connect(m_reply, &QNetworkReply::finished, this, answered); // without any answer
}

void Upload::cancel()
{
    if (!m_reply)
        return;
    QNetworkReply *r = m_reply;
    m_reply = nullptr;
    r->disconnect(this);
    r->abort();
    r->deleteLater();
}

void Upload::finish()
{
    QNetworkReply *r = m_reply;
    m_reply = nullptr;
    r->deleteLater();
    QByteArray body = r->read(1 << 16);
    int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (r->error() != QNetworkReply::NoError) {
        // It turns away programs it does not know, whatever they send.
        if (m_host == &litterbox && code == 403)
            emit failed(tr("Litterbox does not take uploads from Trophy at the moment. A shorter "
                           "part goes to Catbox instead."));
        else
            emit failed(code ? tr("%1 refused the clip (error %2).").arg(m_host->name).arg(code)
                         : tr("Cannot reach %1: %2").arg(m_host->name, r->errorString()));
        return;
    }
    QUrl link(QString::fromUtf8(body).trimmed(), QUrl::StrictMode);
    if (!link.isValid() || link.scheme() != "https" || link.host().isEmpty()) {
        emit failed(tr("%1 did not return a link.").arg(m_host->name));
        return;
    }
    emit done(link.toString(QUrl::FullyEncoded));
}
