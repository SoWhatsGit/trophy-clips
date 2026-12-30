// SPDX-License-Identifier: GPL-3.0-or-later
// Windows: gets new versions from GitHub's releases. It asks once a day, fetches the installer while nobody plays, and
// installs it when Trophy is opened, or when somebody says so, but never while anything is recorded or clips are being
// finished. Only what was signed with our key is ever run, whoever put it there: see packaging/windows/sign.sh.
#pragma once

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QNetworkAccessManager>
#include <QObject>
#include <QTimer>
#include <QUrl>

class QNetworkReply;

struct Release
{
    QString version; // 0.2.1; empty: there is none for us
    QUrl setup, note;
};
// Of what GitHub says about the newest release. Drafts and test versions are none.
Release releaseFrom(const QByteArray &json);
bool newerVersion(const QString &a, const QString &than);

// What sign.sh writes: which file it is, and that we say so.
struct Note
{
    QString version; // empty: not from us, or damaged
    qint64 size = 0;
    QByteArray sha256;
};
Note noteFrom(const QByteArray &text, const QByteArray &key);
QByteArray updateKey(); // the public half of ours

class Updater : public QObject
{
    Q_OBJECT
public:
    explicit Updater(QObject *parent = nullptr, const QByteArray &key = updateKey());
    ~Updater() override;
    static bool possible(); // not for the folder that runs anywhere: only what was installed
    // The version whose installer is here and checked, or empty.
    QString ready() const
    {
        return m_ready;
    }
    // What to tell somebody who asked.
    QString said() const
    {
        return m_said;
    }
    void look(); // now, because somebody asked
    // When Trophy opens, before anything else. True: this program has to end, as the installer runs.
    bool installAtStart(bool background);
    bool install(bool background, QString *why);
    // After an update, the first time: the version it is now. Else empty.
    static QString updated();
    // Whether this computer has something better to do. For tests it can be replaced.
    static bool (*busy)();

public slots:
    void setPlaying(bool on); // the recorder sees a game in front
signals:
    void changed();

private:
    void tick();
    void ask();
    void fetchNote();
    void fetchSetup();
    void finishSetup();
    void findReady();
    void fail(const QString &what, const QString &why);
    void say(const QString &text);
    QNetworkReply *get(const QUrl &url);
    void drop();

    QByteArray m_key;
    QNetworkAccessManager m_net;
    QNetworkReply *m_reply = nullptr;
    QTimer m_timer;
    QElapsedTimer m_asked;
    qint64 m_wait = 0; // until the next look, in ms
    bool m_byHand = false, m_playing = false;
    Release m_release;
    Note m_note;
    QByteArray m_noteText;
    QFile m_file;
    qint64 m_got = 0;
    QCryptographicHash m_hash{ QCryptographicHash::Sha256 };
    QString m_ready, m_said;
};
