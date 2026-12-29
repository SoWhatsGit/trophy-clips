// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/upload.h"

extern "C"
{
#include "core/os.h"
}

#include <QFile>
#include <QHttpMultiPart>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QUrl>

// catbox.moe/tools.php and catbox.moe/faq.php
static const char kUrl[] = "https://catbox.moe/user/api.php";

QString discordLink(const QString &link, int width, int height)
{
    QString s = "https://x266.mov/e/" + link;
    if (width > 0 && height > 0 && width * 9 != height * 16) // it assumes 1920x1080
        s += QString("?w=%1&h=%2").arg(width).arg(height);
    return s;
}

bool suffers(qint64 partBytes, double seconds, int width, int height, double fps)
{
    // About 5.5 Mb/s for 1440p at 60 fps, or five minutes of that.
    double least = width * double(height) * fps * .025 / 8 * seconds;
    return partBytes > kLargestUpload && least > kLargestUpload;
}

// Catbox knows files by their content, and gives the link from the last time. If that upload broke off, it leads to an
// empty file for ever, however often the same is sent. So every upload is different: by a box at the end that players skip.
static void makeUnique(const QString &path)
{
    QByteArray box("\0\0\0\x18"
                   "free",
                   8);
    for (int i = 0; i < 2; i++)
    {
        const quint64 r = QRandomGenerator::system()->generate64();
        box.append(reinterpret_cast<const char *>(&r), sizeof r);
    }
    QFile f(path);
    const qint64 size = f.size();
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append) || f.write(box) != box.size() || !f.flush())
    {
        LOGN("the copy of a clip could not be changed; Catbox may know it already");
        if (f.isOpen())
            f.resize(size);
    }
}

void Upload::start(const QString &path)
{
    cancel();
    makeUnique(path);
    auto *file = new QFile(path);
    if (!file->open(QIODevice::ReadOnly))
    {
        emit failed(file->errorString());
        delete file;
        return;
    }
    m_size = file->size();
    auto *form = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    QHttpPart type;
    type.setRawHeader("Content-Disposition", "form-data; name=\"reqtype\"");
    type.setBody("fileupload");
    form->append(type);
    QHttpPart p;
    // Not the real name, which says when it was recorded.
    p.setRawHeader("Content-Disposition",
                   "form-data; name=\"fileToUpload\"; filename=\"clip.mp4\"");
    p.setRawHeader("Content-Type", "video/mp4");
    p.setBodyDevice(file);
    file->setParent(form);
    form->append(p);

    QByteArray test = qgetenv("TROPHY_UPLOAD_URL");
    QNetworkRequest r(QUrl(test.isEmpty() ? QString::fromLatin1(kUrl) : QString::fromUtf8(test)));
    r.setHeader(QNetworkRequest::UserAgentHeader, "trophy-clips/" TROPHY_VERSION);
    r.setTransferTimeout(300000); // without any progress; some take long to store a large file
    m_reply = m_net.post(r, form);
    form->setParent(m_reply);
    connect(m_reply, &QNetworkReply::uploadProgress, this, [this](qint64 sent, qint64 total)
    {
        if (total > 0)
            emit progress(int(sent * 100 / total));
    });
    connect(m_reply, &QNetworkReply::finished, this, &Upload::finish);
}

void Upload::ask(const QString &link)
{
    cancel();
    QByteArray test = qgetenv("TROPHY_UPLOAD_URL");
    QNetworkRequest r(QUrl(test.isEmpty() ? link : QString::fromUtf8(test)));
    r.setHeader(QNetworkRequest::UserAgentHeader, "trophy-clips/" TROPHY_VERSION);
    r.setTransferTimeout(8000);
    // One byte, not HEAD: Catbox answers that with 200 for files it does not have.
    r.setRawHeader("Range", "bytes=0-0");
    m_reply = m_net.get(r);
}

// How large the whole file is, or -1 if the host does not say.
static qint64 whole(const QNetworkReply *r)
{
    bool ok = false;
    const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray range = r->rawHeader("Content-Range"); // bytes 0-0/12345
    const QByteArray size = code == 206 ? range.mid(range.indexOf('/') + 1) : code == 200 ? r->rawHeader("Content-Length")
                                                                                          : QByteArray();
    const qint64 n = size.toLongLong(&ok);
    return ok ? n : -1;
}

void Upload::check(const QString &link)
{
    ask(link);
    auto answered = [this]
    {
        const int code = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool gone = code == 404 || code == 410 || whole(m_reply) == 0;
        cancel(); // in case the whole file is on its way
        emit checked(gone);
    };
    connect(m_reply, &QNetworkReply::metaDataChanged, this, answered);
    connect(m_reply, &QNetworkReply::finished, this, answered); // without any answer
}

// Catbox may give a link and store nothing (29 December 2026), and nobody would know before they open it.
void Upload::verify(const QString &link)
{
    ask(link);
    auto answered = [this, link]
    {
        const qint64 there = whole(m_reply);
        cancel();
        if (there < 0 || there == m_size)
        {
            emit done(link);
            return;
        }
        LOGN("Catbox gave a link, but has %lld of %lld bytes", (long long)there, (long long)m_size);
        emit failed(there ? tr("Catbox did not store the whole clip.") : tr("Catbox gave a link, but the file behind it is empty."));
    };
    connect(m_reply, &QNetworkReply::metaDataChanged, this, answered);
    connect(m_reply, &QNetworkReply::finished, this, answered);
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
    if (r->error() != QNetworkReply::NoError)
    {
        emit failed(code ? tr("Catbox refused the clip (error %1).").arg(code)
                         : tr("Cannot reach Catbox: %1").arg(r->errorString()));
        return;
    }
    QUrl link(QString::fromUtf8(body).trimmed(), QUrl::StrictMode);
    if (!link.isValid() || link.scheme() != "https" || link.host().isEmpty())
    {
        const QByteArray said = body.contains("://") ? QByteArray("something with a link in it") : body.simplified().left(200);
        LOGN("Catbox answered %d with %d bytes: %s", code, int(body.size()), said.constData());
        emit failed(tr("Catbox did not return a link."));
        return;
    }
    verify(link.toString(QUrl::FullyEncoded));
}
