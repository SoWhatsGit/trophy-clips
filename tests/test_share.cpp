// SPDX-License-Identifier: GPL-3.0-or-later
// Cuts a made-up clip whose pictures are numbered by brightness and whose tracks
// are tones, and shares it with a server of our own. Makes no sound.
#include "gui/core.h"
extern "C"
{
#include "core/decoder.h"
}
#include "share/timeline.h"
#include "share/window.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDragEnterEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QSlider>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

// What people get to paste, for the made-up clip.
static QString forDiscord(const QString &link)
{
    return discordLink(link, 320, 180);
}

static const int kTone[] = { 440, 800, 1500 }; // mix (which is not one here), game, mic

class TestShare : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_clip;

    static bool run(const QStringList &args)
    {
        QProcess p;
        p.setProcessChannelMode(QProcess::ForwardedChannels);
        p.start("ffmpeg", QStringList{ "-v", "error", "-nostdin", "-y" } + args);
        return p.waitForFinished(60000) && p.exitCode() == 0;
    }

    static double loud(const cb_clip_sound &s, int track, double from, int hz)
    {
        const int n = 24000;
        int64_t at = int64_t(from * CB_CLIP_RATE);
        if (at + n > s.frames[track])
            return -1;
        double re = 0, im = 0;
        for (int i = 0; i < n; i++)
        {
            double v = s.pcm[track][(at + i) * 2] / 32768., a = 2 * M_PI * hz * i / CB_CLIP_RATE;
            re += v * cos(a);
            im += v * sin(a);
        }
        return 2 * sqrt(re * re + im * im) / n;
    }

    // Which picture of the clip this is; they get brighter one by one.
    static int number(const QImage &i)
    {
        QColor c = i.pixelColor(i.width() / 2, i.height() / 2);
        double y = (.2126 * c.red() + .7152 * c.green() + .0722 * c.blue()) * 219 / 255 + 16;
        return qRound((y - 20) / 2);
    }

    struct Server : QTcpServer
    {
        QByteArray got, sent, answer, forCheck = "206 Partial Content";
        qint64 stored = -1; // -1: all that was sent
        qint64 size = 0;
        int requests = 0, checks = 0;
        bool ranged = false;
        Server()
        {
            listen(QHostAddress::LocalHost);
            connect(this, &QTcpServer::newConnection, this, [this]
            {
                QTcpSocket *s = nextPendingConnection();
                got.clear();
                connect(s, &QTcpSocket::readyRead, this, [this, s]
                {
                    got += s->readAll();
                    qsizetype head = got.indexOf("\r\n\r\n");
                    if (head > 0 && got.startsWith("GET"))
                    {
                        checks++;
                        const qint64 all = stored < 0 ? size : stored;
                        if (all && forCheck.startsWith("206"))
                            s->write("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-0/" + QByteArray::number(all) +
                                     "\r\nContent-Length: 1\r\nConnection: close\r\n\r\n.");
                        else // as Catbox does for an empty file
                            s->write("HTTP/1.1 " + (all ? forCheck : "200 OK") + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                        ranged = got.contains("bytes=0-0");
                        s->disconnectFromHost();
                        return;
                    }
                    static const QRegularExpression len("content-length: (\\d+)",
                                                        QRegularExpression::CaseInsensitiveOption);
                    auto m = len.match(QString::fromLatin1(got.left(head)));
                    if (head > 0 && got.size() >= head + 4 + m.captured(1).toLongLong())
                    {
                        requests++;
                        sent = got;
                        const QByteArray form = got.mid(head + 4); // the file is the last part of it
                        const QByteArray end = "\r\n" + form.left(form.indexOf("\r\n")) + "--";
                        size = form.lastIndexOf(end) - form.indexOf("\r\n\r\n", form.indexOf("clip.mp4")) - 4;
                        s->write(answer);
                        s->disconnectFromHost();
                    }
                });
            });
        }
        QByteArray file() const
        {
            const qsizetype from = sent.indexOf("ftyp") - 4;
            return sent.mid(from, size);
        }
        void say(const QByteArray &status, const QByteArray &body)
        {
            answer = "HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(body.size()) +
                     "\r\nConnection: close\r\n\r\n" + body;
        }
    };

    // Every picture from `start` on: its time and what it looks like.
    static QList<QPair<double, QImage>> pictures(cb_clip *c, double start)
    {
        QList<QPair<double, QImage>> l;
        double t;
        cb_clip_seek(c, start);
        while (cb_clip_next(c, &t) > 0)
        {
            QImage i(160, 90, QImage::Format_RGB32);
            if (cb_clip_draw(c, i.bits(), 160, 90, int(i.bytesPerLine())) < 0)
                break;
            l << qMakePair(t, i);
        }
        return l;
    }

    static int difference(const QImage &a, const QImage &b)
    {
        int d = 0;
        for (int y = 0; y < a.height(); y++)
            for (int x = 0; x < a.width(); x++)
            {
                QColor p = a.pixelColor(x, y), q = b.pixelColor(x, y);
                d = qMax(d, qMax(qAbs(p.red() - q.red()), qMax(qAbs(p.green() - q.green()),
                                                               qAbs(p.blue() - q.blue()))));
            }
        return d;
    }

    int copies() const
    {
        return int(QDir(Copies::folder()).entryList({ "*.mp4", "*.part" }, QDir::Files).size());
    }

private slots:
    void initTestCase()
    {
        // Not every GPU there is: one that hangs takes the desktop with it.
        if (qEnvironmentVariableIsEmpty("TROPHY_DECODER"))
            qputenv("TROPHY_DECODER", "cuda");
#ifdef Q_OS_WIN
        qputenv("TROPHY_HOME", (m_dir.path() + "/home").toUtf8());
#else
        qputenv("XDG_CONFIG_HOME", m_dir.path().toUtf8());
        qputenv("XDG_CACHE_HOME", m_dir.path().toUtf8());
        qputenv("XDG_STATE_HOME", m_dir.path().toUtf8());
#endif
        QDir(m_dir.path()).mkdir("temp");
        for (const char *name : { "TMPDIR", "TEMP", "TMP" })
            qputenv(name, m_dir.filePath("temp").toUtf8());
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("needs the ffmpeg program to make a clip");
        if (!avcodec_find_encoder_by_name("libx264"))
            QSKIP("needs an FFmpeg with libx264 to make a clip");
        m_clip = m_dir.filePath("clip ü.mp4");
        QStringList a = { "-f", "lavfi", "-i",
                          "color=black:s=320x180:r=30:d=3,format=yuv420p,geq=lum=20+N*2:cb=128:cr=128" };
        for (int hz : kTone)
            a << "-f" << "lavfi" << "-i" << QString("sine=f=%1:r=48000:d=3,volume=2").arg(hz);
        a << "-map" << "0" << "-map" << "1" << "-map" << "2" << "-map" << "3" << "-c:v" << "libx264"
          << "-qp" << "4" << "-g" << "60" << "-color_range" << "tv" << "-colorspace" << "bt709"
          << "-c:a" << "aac" << "-ac" << "2";
        const char *names[] = { "mix", "game", "mic" };
        for (int i = 0; i < 3; i++)
            a << QString("-metadata:s:a:%1").arg(i) << QString("handler_name=%1").arg(names[i]);
        QVERIFY(run(a << m_clip));
    }

    void gpu_data()
    {
        QTest::addColumn<QStringList>("codec");
        QTest::newRow("h264") << QStringList{ "libx264", "-preset", "veryfast", "-bf", "2" };
        QTest::newRow("hevc") << QStringList{ "libx265", "-preset", "ultrafast", "-x265-params", "log-level=none" };
        QTest::newRow("av1") << QStringList{ "libsvtav1", "-preset", "12", "-svtav1-params", "lp=2" };
    }

    // The GPU's pictures are the processor's, also if it gives up on the way.
    void gpu()
    {
        QFETCH(QStringList, codec);
        QString file = m_dir.filePath("large.mp4");
        QVERIFY(run(QStringList{ "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=2,format=yuv420p", "-g", "30",
                                 "-color_range", "tv", "-colorspace", "bt709", "-c:v" } +
                        codec
                    << file));
        char err[768];
        QByteArray path = file.toUtf8(), before = qgetenv("TROPHY_DECODER");
        qputenv("TROPHY_DECODER", "software");
        cb_clip *c = cb_clip_open(path, err, sizeof err);
        qputenv("TROPHY_DECODER", before);
        QVERIFY2(c, err);
        QVERIFY(!cb_clip_on_gpu(c));
        auto right = pictures(c, 0), late = pictures(c, 1.5);
        cb_clip_close(&c);
        QCOMPARE(right.size(), 60);

        bool used = false;
        for (int broken : { 0, 1, 40 })
        {
            cb_decoder_break_after = broken;
            c = cb_clip_open(path, err, sizeof err);
            QVERIFY2(c, err);
            bool gpu = cb_clip_on_gpu(c);
            auto got = pictures(c, 0);
            used |= gpu && (broken || cb_clip_on_gpu(c));
            bool left = !broken || !cb_clip_on_gpu(c);
            auto end = pictures(c, 1.5);
            cb_clip_close(&c);
            cb_decoder_break_after = 0;
            QVERIFY(left);
            QCOMPARE(got.size(), right.size());
            QCOMPARE(end.size(), late.size());
            for (int i = 0; i < got.size(); i++)
            {
                QCOMPARE(got[i].first, right[i].first);
                QVERIFY2(difference(got[i].second, right[i].second) <= 3, qPrintable(QString::number(i)));
            }
        }
        if (!used)
            QSKIP("no GPU to decode this with here");
    }

    void cut_data()
    {
        QTest::addColumn<QByteArray>("encoder");
        QTest::newRow("whatever works") << QByteArray();
        for (const char *e : { "h264_nvenc", "libx264", "libopenh264" }) // not every FFmpeg has all
            QTest::newRow(e) << QByteArray(e);
    }

    void cut()
    {
        QFETCH(QByteArray, encoder);
        if (!encoder.isEmpty() && !avcodec_find_encoder_by_name(encoder))
            QSKIP("this FFmpeg does not have it");
        qputenv("TROPHY_SHARE_ENCODER", encoder);
        auto reset = qScopeGuard([]
        {
            qunsetenv("TROPHY_SHARE_ENCODER");
        });
        char err[768];
        QByteArray from = m_clip.toUtf8(), to = m_dir.filePath("out.mp4").toUtf8();
        cb_clip_cut c = {};
        c.from = from;
        c.to = to;
        c.start = 1; // between keyframes
        c.end = 2.5;
        c.tracks = 0b110;
        int failed = cb_clip_export(&c, err, sizeof err);
        if (failed && encoder == "h264_nvenc")
            QSKIP("no NVIDIA encoder here");
        if (failed && encoder == "libopenh264")
            QSKIP("only Fedora's stand-in for it");
        QVERIFY2(!failed, err);

        cb_clip *k = cb_clip_open(to, err, sizeof err);
        QVERIFY2(k, err);
        const cb_clip_info *i = cb_clip_get_info(k);
        QCOMPARE(i->width, 320);
        QCOMPARE(i->height, 180);
        QCOMPARE(i->n_tracks, 1);
        QVERIFY2(qAbs(i->seconds - 1.5) < .04, qPrintable(QString::number(i->seconds)));
        double t;
        int n = 0;
        while (cb_clip_next(k, &t) > 0)
        {
            QImage img(320, 180, QImage::Format_RGB32);
            QCOMPARE(cb_clip_draw(k, img.bits(), 320, 180, int(img.bytesPerLine())), 0);
            QVERIFY2(qAbs(t - n / 30.) < .002, qPrintable(QString("%1 %2").arg(n).arg(t)));
            QVERIFY2(qAbs(number(img) - (30 + n)) <= 1, qPrintable(QString("%1: %2").arg(n).arg(number(img))));
            n++;
        }
        QCOMPARE(n, 45);
        cb_clip_close(&k);

        cb_clip_sound s;
        QVERIFY(!cb_clip_sound_load(&s, to, err, sizeof err));
        QVERIFY(qAbs(s.frames[0] - 72000) < 1100);
        QVERIFY(loud(s, 0, .3, 440) < .01);
        QVERIFY(loud(s, 0, .3, 800) > .1);
        QVERIFY(loud(s, 0, .3, 1500) > .1);
        const double game = loud(s, 0, .3, 800), mic = loud(s, 0, .3, 1500);
        cb_clip_sound_free(&s);

        // the game at half, the mic at one and a half
        int volume[CB_CLIP_TRACKS] = { 100, 50, 150 };
        c.volume = volume;
        QVERIFY2(!cb_clip_export(&c, err, sizeof err), err);
        QVERIFY(!cb_clip_sound_load(&s, to, err, sizeof err));
        QVERIFY(qAbs(loud(s, 0, .3, 800) / game - .5) < .03);
        QVERIFY(qAbs(loud(s, 0, .3, 1500) / mic - 1.5) < .08);
        cb_clip_sound_free(&s);
    }

    void limits()
    {
        char err[768];
        QByteArray noise = m_dir.filePath("noise.mp4").toUtf8(), to = m_dir.filePath("small.mp4").toUtf8();
        QVERIFY(run({ "-f", "lavfi", "-i", "color=gray:s=640x360:r=30:d=4,noise=alls=80:allf=t",
                      "-c:v", "libx264", "-qp", "20", "-preset", "ultrafast", QString::fromUtf8(noise) }));
        cb_clip_cut c = {};
        c.from = noise;
        c.to = to;
        c.end = 4;
        QVERIFY(!cb_clip_export(&c, err, sizeof err)); // no sound, no limit
        qint64 free = QFileInfo(QString::fromUtf8(to)).size();
        c.max_bytes = 1500000;
        QVERIFY(free > c.max_bytes);
        QVERIFY2(!cb_clip_export(&c, err, sizeof err), err);
        qint64 held = QFileInfo(QString::fromUtf8(to)).size();
        QVERIFY2(held <= c.max_bytes && held > c.max_bytes / 2, qPrintable(QString::number(held)));

        // what cannot work says so, and leaves the last good file and no other
        c.max_bytes = 20000;
        QVERIFY(cb_clip_export(&c, err, sizeof err) && *err);
        c.max_bytes = 0;
        c.progress = [](void *, int percent)
        {
            return int(percent > 30);
        };
        QVERIFY(cb_clip_export(&c, err, sizeof err) && !*err);
        c.from = "/nonexistent.mp4";
        QVERIFY(cb_clip_export(&c, err, sizeof err) && *err);
        QCOMPARE(QFileInfo(QString::fromUtf8(to)).size(), held);
        QVERIFY(!QFile::exists(QString::fromUtf8(to) + ".part"));
    }

    void player()
    {
        Player p;
        p.silence();
        p.setSize(QSize(320, 180));
        QImage last;
        int shown = 0;
        connect(&p, &Player::picture, this, [&](const QImage &i)
        {
            last = i;
            shown++;
        });
        QString why;
        QVERIFY2(p.open(m_clip, &why), qPrintable(why));
        QTRY_VERIFY(shown > 0 && number(last) <= 1);
        for (int n : { 70, 10, 11, 45, 89, 0 })
        { // forwards, backwards, next to it, the last
            p.seek(n / 30.);
            QTRY_VERIFY2(qAbs(number(last) - n) <= 1, qPrintable(QString("%1: %2").arg(n).arg(number(last))));
        }
        QSignalSpy stopped(&p, &Player::stopped);
        shown = 0;
        QElapsedTimer t;
        t.start();
        p.play(.5, 1.5);
        QVERIFY(stopped.wait(4000));
        QVERIFY2(qAbs(t.elapsed() - 1000) < 150, qPrintable(QString::number(t.elapsed())));
        QVERIFY2(shown >= 20, qPrintable(QString::number(shown)));
        QTRY_VERIFY(qAbs(number(last) - 45) <= 2);
        QCOMPARE(p.position(), 1.5);
    }

    // A video from the file manager.
    void drop()
    {
        ShareWindow w;
        w.silence();
        w.show();
        auto drag = [&](const QList<QUrl> &urls)
        {
            QMimeData m;
            m.setUrls(urls);
            QT_WARNING_PUSH QT_WARNING_DISABLE_DEPRECATED // the other constructor is too new
                QDragEnterEvent in(QPoint(50, 50), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::NoModifier);
            QT_WARNING_POP
            in.ignore();
            QApplication::sendEvent(&w, &in);
            if (!in.isAccepted())
                return false;
            QDropEvent d(QPointF(50, 50), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&w, &d);
            return d.isAccepted() && d.dropAction() == Qt::CopyAction;
        };
        const QUrl clip = QUrl::fromLocalFile(m_clip);
        QVERIFY(!drag({ QUrl::fromLocalFile(m_dir.filePath("notes.txt")) }));
        QVERIFY(!drag({ QUrl("https://example.com/a.mp4") }));
        QVERIFY(!drag({ clip, clip }));
        QVERIFY(!w.findChild<QPushButton *>("share")->isEnabled());
        QVERIFY(drag({ clip }));
        QTRY_VERIFY(w.findChild<QPushButton *>("share")->isEnabled());
    }

    void share()
    {
        Server server;
        qputenv("TROPHY_UPLOAD_URL", QString("http://127.0.0.1:%1/up").arg(server.serverPort()).toUtf8());
        ShareWindow w;
        w.silence();
        w.show();
        QVERIFY(!w.findChild<QPushButton *>("share")->isEnabled());
        QVERIFY(!w.open("/nonexistent.mp4"));
        QVERIFY(w.open(m_clip));

        auto box = [&](int i)
        {
            return w.findChild<QCheckBox *>(QString("track%1").arg(i));
        };
        QVERIFY(box(0)->isChecked() && !box(1)->isChecked() && box(2)->text() == "mic");
        box(1)->click();
        box(2)->click();
        QVERIFY(!box(0)->isChecked() && box(1)->isChecked() && box(2)->isChecked());
        box(0)->click();
        QVERIFY(box(0)->isChecked() && !box(1)->isChecked() && !box(2)->isChecked());
        box(2)->click();

        w.findChild<Timeline *>("timeline")->setPart(1, 2);
        QTest::qWait(300);
        QString shots = qEnvironmentVariable("SHOTS");
        if (!shots.isEmpty())
            w.grab().save(shots + "/qt_share.png");

        auto *message = w.findChild<QLabel *>("message");
        auto *link = w.findChild<QLineEdit *>("link");
        QApplication::clipboard()->setText("before");
        server.say("503 Busy", "no");
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("503"), 20000);
        QVERIFY(!link->isVisible());
        server.say("200 OK", "<html>not what we expect</html>");
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("did not return a link"), 20000);
        QCOMPARE(QApplication::clipboard()->text(), "before");

        server.say("200 OK", "https://files.catbox.moe/empty.mp4\n");
        server.stored = 0;
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("is empty"), 20000);
        const QByteArray first = server.file();
        server.stored = 1000;
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("the whole clip"), 20000);
        // the same clip, but not the same file: Catbox would give the link of the one that it lost
        QCOMPARE(server.file().size(), first.size() + 24);
        QVERIFY(server.file().startsWith(first));
        server.stored = -1;
        QVERIFY(!link->isVisible());
        QCOMPARE(QApplication::clipboard()->text(), "before");
        QCOMPARE(w.findChild<QPushButton *>("share")->text(), "Get a link"); // it is not remembered

        server.say("200 OK", "https://files.catbox.moe/abc.mp4\n");
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(link->isVisible(), 20000);
        QCOMPARE(link->text(), forDiscord("https://files.catbox.moe/abc.mp4"));
        QCOMPARE(QApplication::clipboard()->text(), forDiscord("https://files.catbox.moe/abc.mp4"));
        w.findChild<QPushButton *>("copyPlain")->click();
        QCOMPARE(QApplication::clipboard()->text(), "https://files.catbox.moe/abc.mp4");
        w.findChild<QPushButton *>("copyDiscord")->click();
        QCOMPARE(QApplication::clipboard()->text(), forDiscord("https://files.catbox.moe/abc.mp4"));
        QCOMPARE(server.requests, 5);
        QCOMPARE(server.checks, 3);
        if (!shots.isEmpty())
            w.grab().save(shots + "/qt_shared.png");

        // what was sent: the fields, no trace of the real name, and a whole clip
        QVERIFY(server.sent.contains("name=\"reqtype\"\r\n") && !server.sent.contains("72h"));
        QVERIFY(server.sent.contains("name=\"fileToUpload\"; filename=\"clip.mp4\""));
        QVERIFY(!server.sent.contains("clip \xc3\xbc"));
        qsizetype from = server.sent.indexOf("ftyp") - 4;
        QVERIFY(from > 0);
        QFile f(m_dir.filePath("sent.mp4"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(server.sent.mid(from));
        f.close();
        char err[768];
        cb_clip_sound s;
        QVERIFY(!cb_clip_sound_load(&s, f.fileName().toUtf8(), err, sizeof err));
        QCOMPARE(s.n, 1);
        QVERIFY(loud(s, 0, .3, 1500) > .1 && loud(s, 0, .3, 440) < .01 && loud(s, 0, .3, 800) < .01);
        cb_clip_sound_free(&s);

        const QString plain = "https://files.catbox.moe/a.mp4";
        QCOMPARE(discordLink(plain, 2560, 1440), "https://x266.mov/e/" + plain);
        QCOMPARE(discordLink(plain, 3440, 1440), "https://x266.mov/e/" + plain + "?w=3440&h=1440");

        // made to fit into Catbox; says so if that would show, and only then
        QVERIFY(!suffers(150000000, 900, 2560, 1440, 60)); // is that small already
        QVERIFY(!suffers(500000000, 120, 2560, 1440, 60));
        QVERIFY(suffers(500000000, 600, 2560, 1440, 60));
        QVERIFY(!w.findChild<QLabel *>("times")->text().contains("shorter"));

        // the first part again: same link, without another upload
        auto *button = w.findChild<QPushButton *>("share");
        const int before = server.requests;
        QCOMPARE(button->text(), "Copy the link");
        QApplication::clipboard()->setText("other");
        button->click();
        QTRY_COMPARE(QApplication::clipboard()->text(), forDiscord("https://files.catbox.moe/abc.mp4"));
        QVERIFY(message->text().startsWith("Already shared"));
        QCOMPARE(server.requests, before);
        QCOMPARE(server.checks, 4);
        QVERIFY(server.ranged);

        // a slightly different one is new, and so is one with other tracks
        w.findChild<Timeline *>("timeline")->setPart(1, 2.1);
        QCOMPARE(button->text(), "Get a link");
        QVERIFY(!link->isVisible()); // that of the other part
        w.findChild<Timeline *>("timeline")->setPart(1, 2);
        QCOMPARE(button->text(), "Copy the link");
        QVERIFY(link->isVisible() && message->text() == "You shared this part.");
        box(1)->click();
        QCOMPARE(button->text(), "Get a link");
        box(1)->click();

        // so is another volume, but only of a track that is heard
        auto volume = [&](int i)
        {
            return w.findChild<QSlider *>(QString("volume%1").arg(i));
        };
        QVERIFY(volume(2)->isEnabled() && !volume(1)->isEnabled());
        volume(1)->setValue(30);
        QCOMPARE(button->text(), "Copy the link");
        volume(2)->setValue(60);
        QCOMPARE(button->text(), "Get a link");
        if (!shots.isEmpty())
            w.grab().save(shots + "/qt_volume.png");
        server.say("200 OK", "https://files.catbox.moe/quiet.mp4");
        button->click();
        QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), forDiscord("https://files.catbox.moe/quiet.mp4"), 20000);
        {
            ShareWindow again;
            again.silence();
            QVERIFY(again.open(m_clip));
            QCOMPARE(again.findChild<QSlider *>("volume2")->value(), 60);
            QCOMPARE(again.findChild<QPushButton *>("share")->text(), "Copy the link");
        }
        volume(2)->setValue(98); // close enough to be meant
        QCOMPARE(volume(2)->value(), 100);
        QCOMPARE(button->text(), "Copy the link");

        // the host lost it: upload again
        server.forCheck = "404 Not Found";
        server.say("200 OK", "https://files.catbox.moe/new.mp4");
        const QString copy = QDir(Copies::folder()).entryInfoList({ "*.mp4" }, QDir::Files, QDir::Time | QDir::Reversed)[0].filePath();
        const qint64 had = QFileInfo(copy).size();
        const int kept = copies();
        button->click();
        QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), forDiscord("https://files.catbox.moe/new.mp4"), 20000);
        QCOMPARE(server.requests, before + 2);
        QCOMPARE(copies(), kept); // from the copy that was still there
        QCOMPARE(QFileInfo(copy).size(), had + 24);
        server.forCheck = "206 Partial Content";

        // or has nothing left of it, or never had
        QTRY_VERIFY(button->isEnabled());
        server.stored = 0;
        button->click();
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("is empty"), 20000);
        QCOMPARE(server.requests, before + 3);
        server.stored = -1;

        // so do the buttons next to a link from before, which copy it only if it leads somewhere
        {
            ShareWindow again;
            again.silence();
            again.show();
            QVERIFY(again.open(m_clip));
            QVERIFY(again.findChild<QLineEdit *>("link")->isVisible());
            const int looked = server.checks;
            again.findChild<QPushButton *>("copyPlain")->click();
            QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), "https://files.catbox.moe/new.mp4", 20000);
            QCOMPARE(server.checks, looked + 1);
            QCOMPARE(server.requests, before + 3);
            again.findChild<QPushButton *>("copyDiscord")->click(); // known to work by now
            QCOMPARE(QApplication::clipboard()->text(), forDiscord("https://files.catbox.moe/new.mp4"));
            QCOMPARE(server.checks, looked + 1);
        }
        {
            ShareWindow again;
            again.silence();
            again.show();
            QVERIFY(again.open(m_clip));
            server.forCheck = "404 Not Found";
            QApplication::clipboard()->setText("other");
            again.findChild<QPushButton *>("copyPlain")->click();
            QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), "https://files.catbox.moe/new.mp4", 20000);
            QCOMPARE(server.requests, before + 4); // sent again
            server.forCheck = "206 Partial Content";
        }

        // renamed, and in a new window: the trim is back, with its link
        QString renamed = m_dir.filePath("renamed.mp4");
        QVERIFY(QFile::copy(m_clip, renamed));
        {
            ShareWindow again;
            again.silence();
            again.show();
            QVERIFY(again.open(renamed));
            auto *line = again.findChild<Timeline *>("timeline");
            QCOMPARE(line->start(), 1.);
            QCOMPARE(line->end(), 2.);
            QVERIFY(again.findChild<QCheckBox *>("track2")->isChecked());
            QVERIFY(!again.findChild<QCheckBox *>("track0")->isChecked());
            QCOMPARE(again.findChild<QLineEdit *>("link")->text(), forDiscord("https://files.catbox.moe/new.mp4"));
            QCOMPARE(again.findChild<QPushButton *>("share")->text(), "Copy the link");
            if (!shots.isEmpty())
            {
                QTest::qWait(300);
                again.grab().save(shots + "/qt_again.png");
            }
        }

        // a week later: no need to ask, it has expired
        char dir[512];
        cb_state_dir(dir, sizeof dir);
        QFile list(QString::fromUtf8(dir) + "/shared.json");
        QVERIFY(list.open(QIODevice::ReadWrite));
        QByteArray json = list.readAll();
        static const QRegularExpression when("\"expires\": \\d+");
        json = QString::fromUtf8(json).replace(when, "\"expires\": 1000").toUtf8();
        list.resize(0);
        list.seek(0);
        list.write(json);
        list.close();
        {
            ShareWindow later;
            later.silence();
            later.show();
            QVERIFY(later.open(renamed));
            QVERIFY(later.findChild<QLabel *>("message")->text().contains("expired"));
            QCOMPARE(later.findChild<Timeline *>("timeline")->start(), 1.);
            QCOMPARE(later.findChild<QPushButton *>("share")->text(), "Get a link");
            int checks = server.checks;
            server.say("200 OK", "https://files.catbox.moe/later.mp4");
            later.findChild<QPushButton *>("share")->click();
            QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), forDiscord("https://files.catbox.moe/later.mp4"), 20000);
            QCOMPARE(server.checks, checks + 1); // of the new one
        }

        // closing in the middle of the work must not hang or crash
        box(1)->click();
        w.findChild<QPushButton *>("share")->click();
        w.close();
    }

    // The copies stay until the last of Trophy's programs is gone.
    void leftovers()
    {
        QCOMPARE(copies(), 0); // share() was the last
        auto make = [](const QString &name)
        {
            QFile f(Copies::folder() + '/' + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("x");
        };
        {
            Copies tray;
            {
                Copies window;
                make("a.mp4.part");
                QFile::rename(Copies::folder() + "/a.mp4.part", window.draft("a"));
                QCOMPARE(window.finish(window.draft("a"), "a"), Copies::file("a"));
            }
            QCOMPARE(copies(), 1);
        }
        QCOMPARE(copies(), 0);

#ifndef Q_OS_WIN
        // private, and not where somebody else could have put something
        const QString usual = Copies::folder();
        QVERIFY(usual.startsWith(m_dir.filePath("temp")));
        QVERIFY(!(QFileInfo(usual).permissions() & (QFile::ReadOther | QFile::ReadGroup)));
        QVERIFY(QDir(usual).removeRecursively());
        QVERIFY(QFile::link(m_dir.path(), usual));
        QVERIFY(!Copies::folder().startsWith(m_dir.filePath("temp")));
        QVERIFY(QFile::remove(usual));
        QCOMPARE(Copies::folder(), usual);
#endif

        // after a crash: its lock is worth nothing, and the next one cleans up
        make("b.mp4");
        QFile lock(Copies::folder() + "/1-1.lock");
        QVERIFY(lock.open(QIODevice::WriteOnly));
        lock.write("999999999\ntrophy-clips-gui\n" + QSysInfo::machineHostName().toUtf8() + "\n");
        lock.close();
        {
            Copies next;
            QCOMPARE(copies(), 0);
        }
    }
};

QTEST_MAIN(TestShare)
#include "test_share.moc"
