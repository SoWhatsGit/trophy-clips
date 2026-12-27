// SPDX-License-Identifier: GPL-3.0-or-later
// Sends a file to one of the public hosts that take uploads from programs and
// need no account.
#pragma once

#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPair>

class QNetworkReply;

enum class Answer { Link, Files, Object }; // the link; {"files":[{"url":}]}; {"link":}

struct Host {
    const char *id, *name, *kept; // e.g. "for 7 days"
    const char *url;
    QList<QPair<QByteArray, QByteArray>> fields;
    QByteArray fileField;
    Answer answer;
    qint64 maxBytes; // a little under what the host takes
};

const QList<Host> &hosts();

class Upload : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~Upload() override { cancel(); }
    void start(const Host &host, const QString &file);
    void cancel();
signals:
    void progress(int percent);
    void done(const QString &link);
    void failed(const QString &why);

private:
    void finish();
    QNetworkAccessManager m_net;
    QNetworkReply *m_reply = nullptr;
    const Host *m_host = nullptr;
};
