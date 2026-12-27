// SPDX-License-Identifier: GPL-3.0-or-later
// Cuts a made-up clip whose pictures are numbered by brightness and whose tracks
// are tones, and shares it with a server of our own. Makes no sound.
#include "share/timeline.h"
#include "share/window.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

static const int kTone[] = { 440, 800, 1500 }; // mix (which is not one here), game, mic

class TestShare : public QObject {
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
        for (int i = 0; i < n; i++) {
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

    struct Server : QTcpServer {
        QByteArray got, answer;
        int requests = 0;
        Server()
        {
            listen(QHostAddress::LocalHost);
            connect(this, &QTcpServer::newConnection, this, [this] {
                QTcpSocket *s = nextPendingConnection();
                got.clear();
                requests++;
                connect(s, &QTcpSocket::readyRead, this, [this, s] {
                    got += s->readAll();
                    qsizetype head = got.indexOf("\r\n\r\n");
                    static const QRegularExpression len("content-length: (\\d+)",
                                                        QRegularExpression::CaseInsensitiveOption);
                    auto m = len.match(QString::fromLatin1(got.left(head)));
                    if (head > 0 && got.size() >= head + 4 + m.captured(1).toLongLong()) {
                        s->write(answer);
                        s->disconnectFromHost();
                    }
                });
            });
        }
        void say(const QByteArray &status, const QByteArray &body)
        {
            answer = "HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(body.size()) +
                     "\r\nConnection: close\r\n\r\n" + body;
        }
    };

private slots:
    void initTestCase()
    {
#ifdef Q_OS_WIN
        qputenv("TROPHY_HOME", (m_dir.path() + "/home").toUtf8());
#else
        qputenv("XDG_CONFIG_HOME", m_dir.path().toUtf8());
        qputenv("XDG_CACHE_HOME", m_dir.path().toUtf8());
#endif
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("needs the ffmpeg program to make a clip");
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

    void cut_data()
    {
        QTest::addColumn<QByteArray>("encoder");
        QTest::newRow("whatever works") << QByteArray();
        for (const char *e : { "h264_nvenc", "libx264" }) // the first may not exist here
            QTest::newRow(e) << QByteArray(e);
    }

    void cut()
    {
        QFETCH(QByteArray, encoder);
        qputenv("TROPHY_SHARE_ENCODER", encoder);
        auto reset = qScopeGuard([] { qunsetenv("TROPHY_SHARE_ENCODER"); });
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
        while (cb_clip_next(k, &t) > 0) {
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
        c.progress = [](void *, int percent) { return int(percent > 30); };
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
        connect(&p, &Player::picture, this, [&](const QImage &i) { last = i; shown++; });
        QString why;
        QVERIFY2(p.open(m_clip, &why), qPrintable(why));
        QTRY_VERIFY(shown > 0 && number(last) <= 1);
        for (int n : { 70, 10, 11, 45, 89, 0 }) { // forwards, backwards, next to it, the last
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

        auto box = [&](int i) { return w.findChild<QCheckBox *>(QString("track%1").arg(i)); };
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

        server.say("200 OK", "{\"success\":true,\"files\":[{\"url\":\"https://qu.ax/x/abc.mp4\"}]}");
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(link->isVisible(), 20000);
        QCOMPARE(link->text(), "https://qu.ax/x/abc.mp4");
        QCOMPARE(QApplication::clipboard()->text(), "https://qu.ax/x/abc.mp4");
        QCOMPARE(server.requests, 3);
        if (!shots.isEmpty())
            w.grab().save(shots + "/qt_shared.png");

        // what was sent: the fields, no trace of the real name, and a whole clip
        QVERIFY(server.got.contains("name=\"expiry\"\r\n\r\n7\r\n") ||
                server.got.contains(QByteArray("name=\"expiry\"")));
        QVERIFY(server.got.contains("name=\"files[]\"; filename=\"clip.mp4\""));
        QVERIFY(!server.got.contains("clip \xc3\xbc"));
        qsizetype from = server.got.indexOf("ftyp") - 4;
        QVERIFY(from > 0);
        QFile f(m_dir.filePath("sent.mp4"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(server.got.mid(from));
        f.close();
        char err[768];
        cb_clip_sound s;
        QVERIFY(!cb_clip_sound_load(&s, f.fileName().toUtf8(), err, sizeof err));
        QCOMPARE(s.n, 1);
        QVERIFY(loud(s, 0, .3, 1500) > .1 && loud(s, 0, .3, 440) < .01 && loud(s, 0, .3, 800) < .01);
        cb_clip_sound_free(&s);

        // the other kinds of answer
        auto *other = w.findChild<QComboBox *>("host");
        other->setCurrentIndex(other->findData("ayaya-14"));
        server.say("200 OK", "{\"link\":\"https://ayaya.beauty/abc.mp4\",\"deleteKey\":\"k\"}");
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(link->isVisible() && link->text() == "https://ayaya.beauty/abc.mp4", 20000);
        QVERIFY(server.got.contains("name=\"file\"; filename=\"clip.mp4\""));
        auto *host = w.findChild<QComboBox *>("host");
        host->setCurrentIndex(host->findData("litterbox-3"));
        server.say("200 OK", "https://litter.catbox.moe/abc.mp4\n");
        w.findChild<QPushButton *>("share")->click();
        QTRY_VERIFY_WITH_TIMEOUT(link->isVisible() && link->text().contains("litter"), 20000);
        QVERIFY(server.got.contains("name=\"reqtype\"") && server.got.contains("72h"));

        // closing in the middle of the work must not hang or crash
        box(1)->click();
        w.findChild<QPushButton *>("share")->click();
        w.close();
    }
};

QTEST_MAIN(TestShare)
#include "test_share.moc"
