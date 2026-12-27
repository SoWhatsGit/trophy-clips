// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/upload.h"

#include <QFile>
#include <QHttpMultiPart>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QUrl>

const QList<Host> &hosts()
{
    // What each allows: qu.ax/tos, ayaya.beauty, pomf.lain.la/f/faq.html and
    // litterbox.catbox.moe/tools.php
    static const qint64 mb = 1 << 20;
    static const char quax[] = "https://qu.ax/upload";
    static const QList<Host> list = {
        { "quax-7", "qu.ax", "for 7 days", quax, { { "expiry", "7" } }, "files[]", Answer::Files, 240 * mb },
        { "quax-30", "qu.ax", "for 30 days", quax, { { "expiry", "30" } }, "files[]", Answer::Files, 240 * mb },
        { "quax-ever", "qu.ax", "for good", quax, { { "expiry", "-1" } }, "files[]", Answer::Files, 240 * mb },
        { "ayaya-14", "ayaya.beauty", "for 14 days", "https://ayaya.beauty/-/upload", {}, "file",
          Answer::Object, 1900 * mb },
        { "pomf-ever", "pomf.lain.la", "for good", "https://pomf.lain.la/upload.php", {}, "files[]",
          Answer::Files, 1000 * mb },
        { "litterbox-3", "Litterbox", "for 3 days",
          "https://litterbox.catbox.moe/resources/internals/api.php",
          { { "reqtype", "fileupload" }, { "time", "72h" } }, "fileToUpload", Answer::Link, 950 * mb },
    };
    return list;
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
                   "form-data; name=\"" + host.fileField + "\"; filename=\"clip.mp4\"");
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
        emit failed(code ? tr("%1 refused the clip (error %2).").arg(m_host->name).arg(code)
                         : tr("Cannot reach %1: %2").arg(m_host->name, r->errorString()));
        return;
    }
    QString text = QString::fromUtf8(body).trimmed();
    QJsonObject o = QJsonDocument::fromJson(body).object();
    if (m_host->answer == Answer::Files)
        text = o["files"].toArray().at(0).toObject()["url"].toString();
    else if (m_host->answer == Answer::Object)
        text = o["link"].toString();
    QUrl link(text, QUrl::StrictMode);
    if (!link.isValid() || link.scheme() != "https" || link.host().isEmpty()) {
        emit failed(tr("%1 did not return a link.").arg(m_host->name));
        return;
    }
    emit done(link.toString(QUrl::FullyEncoded));
}
