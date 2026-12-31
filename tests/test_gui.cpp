// SPDX-License-Identifier: GPL-3.0-or-later
// Clicks through the GUI off-screen, with its own settings folder and no
// recorder. Set SHOTS=DIR to keep pictures of it.
#include "gui/core.h"
#include "gui/settings.h"
#include "gui/window.h"
#ifdef Q_OS_WIN
#include "gui/update.h"
#include <QTcpServer>
#include <QTcpSocket>
#endif

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QLayout>
#include <QTemporaryDir>
#include <QVersionNumber>
#include <QtTest>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <csignal>
#endif

static void shot(QWidget *w, const char *name)
{
    QCoreApplication::processEvents(); // rows that came or went
    if (qEnvironmentVariableIsSet("SHOTS"))
        w->grab().save(qEnvironmentVariable("SHOTS") + "/qt_" + name + ".png");
}

static cb_config read()
{
    cb_config c;
    char err[768] = "";
    cb_config_defaults(&c);
    if (cb_config_load(&c, configPath().toUtf8(), 0, err, sizeof err))
        qWarning("%s", err);
    return c;
}

static QStringList games()
{
    cb_pool p = {};
    char err[768];
    QStringList l;
    cb_pool_load(&p, CB_GAME_POOL, err, sizeof err);
    for (int i = 0; i < p.n; i++)
        l << QString::fromUtf8(p.apps[i]);
    cb_pool_free(&p);
    return l;
}

static void click(QWidget *w)
{
    QTest::mouseClick(w, Qt::LeftButton);
}

#include <atomic>
#include <thread>

static QString runsPath()
{
    return QFileInfo(recorderLogPath()).path() + "/runs";
}
static int runs()
{
    return int(QFileInfo(runsPath()).size());
}

// The same, with two clips from before. It outlives the window, but not for long.
static int fakeFinisher()
{
    char err[256];
    intptr_t fd = cb_ipc_listen_finisher(err, sizeof err);
    if (fd < 0)
        return 1;
    cb_events_init();
    int asked = 0;
    QElapsedTimer t;
    t.start();
    while (asked < 24 && t.elapsed() < 20000)
        if (cb_events_wait(fd, 50) & CB_EV_CLIENT)
            cb_ipc_serve(fd, [](void *ud, const char *, char *reply, size_t n)
            {
                int k = ++*static_cast<int *>(ud);
                snprintf(reply, n, "ok\nleft=%d\ndone=0\nfailed=0\npercent=40\ntrouble=\n", k < 8 ? 2 : k < 16 ? 1
                                                                                                               : 0);
            }, &asked);
    cb_ipc_close(fd);
    return 0;
}

// This program again, in place of the recorder. The first run dies without a word,
// the second cannot start, the third works, the fourth is told to end by somebody else, and the
// fifth is ended by force.
static int fakeRecorder()
{
    QFile f(runsPath());
    if (!f.open(QIODevice::Append) || f.write("x") != 1)
        return 1;
    f.close();
    int run = runs();
    char err[256];
    if (run == 2)
    {
        fputs("error: no such luck\n", stderr);
        return 1;
    }
    intptr_t fd = cb_ipc_listen(err, sizeof err);
    if (fd < 0)
    {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    cb_events_init();
    bool stop = false;
    QElapsedTimer t;
    t.start();
    while (!stop && t.elapsed() < (run == 3 ? 30000 : 1500))
        if (cb_events_wait(fd, 50) & CB_EV_CLIENT)
            cb_ipc_serve(fd, [](void *ud, const char *request, char *reply, size_t n)
            {
                *static_cast<bool *>(ud) = !strcmp(request, "stop");
                snprintf(reply, n, "ok\nbuffered_seconds=3.0\nbuffer_seconds=60\nbuffer_mb=9\n"
                                   "encoder=x\nsize=640x360\ntrouble=\nshortcut=\n");
            }, &stop);
    if (run == 1)
        std::_Exit(9);
    if (run == 5)
#ifdef Q_OS_WIN
        TerminateProcess(GetCurrentProcess(), 1); // as the Task Manager does
#else
        raise(SIGKILL);
#endif
    cb_ipc_close(fd);
    fputs("stopped\n", stderr);
    return 0;
}

class TestGui : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    QString m_opened;
public slots:
    void opened(const QUrl &url)
    {
        m_opened = url.toLocalFile();
    }
private slots:
    void initTestCase()
    {
#ifdef Q_OS_WIN
        qputenv("TROPHY_HOME", (m_dir.path() + "/trophy-clips").toUtf8());
        qputenv("TROPHY_SOCKET", "test-gui");
        qputenv("USERPROFILE", m_dir.path().toUtf8()); // clips and their queue are in there
#else
        qputenv("XDG_CONFIG_HOME", m_dir.path().toUtf8());
        qputenv("XDG_STATE_HOME", m_dir.path().toUtf8());
        qputenv("XDG_CACHE_HOME", m_dir.path().toUtf8()); // or the user's own clips would be finished
        qputenv("HOME", m_dir.path().toUtf8());           // the queue is next to them
        qputenv("TROPHY_SOCKET", (m_dir.path() + "/none.sock").toUtf8());
        qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/none"); // or somebody's file manager would open
#endif
        qputenv("PIPEWIRE_REMOTE", "none"); // do not look at the real desktop
    }

    void settings()
    {
        SettingsDialog d;
        d.show();
        d.findChild<QSpinBox *>("seconds")->setValue(90);
        d.findChild<QSpinBox *>("limit")->setValue(25);
        auto *memory = d.findChild<QSpinBox *>("memory");
        auto *plenty = d.findChild<QLabel *>("plenty");
        QCOMPARE(memory->text(), "Automatic");
        QVERIFY(plenty->text().startsWith("The recording takes up to about "));
        // a sixteenth of 16 GB is not quite enough for 90 seconds
        QVERIFY(plenty->text().contains("It is almost lossless.") || plenty->text().contains("It would be almost lossless with a limit of "));
        QVERIFY(!plenty->text().contains("never takes more"));
        shot(&d, "memory");
        memory->setValue(128); // this screen is small, so little is enough
        QVERIFY(plenty->text().contains("up to about 60 MB of memory") && plenty->text().contains("if Trophy takes more than 130 MB"));
        QVERIFY(plenty->text().contains("would be almost lossless with a limit of ") && !plenty->text().contains("Mbit/s"));
        memory->setValue(1 << 17);
        QVERIFY(plenty->text().contains("is almost lossless.") && plenty->text().contains("never takes more than a quarter"));
        memory->setValue(2048);
        auto *buffer = d.findChild<QComboBox *>("buffer");
        QCOMPARE(buffer->currentText(), "Automatic");
        buffer->setCurrentIndex(buffer->findData("av1"));
        auto *codec = d.findChild<QComboBox *>("codec");
        codec->setCurrentIndex(codec->findData("h264"));
        auto *how = d.findChild<QComboBox *>("how"), *quality = d.findChild<QComboBox *>("quality");
        QCOMPARE(how->currentData().toString(), "compress"); // the default
        QCOMPARE(quality->currentText(), "Medium");
        quality->setCurrentIndex(quality->findData("small"));
        // each way to save shows its own options only
        how->setCurrentIndex(how->findData("copy"));
        QVERIFY(!codec->isVisible() && !quality->isVisible());
        QVERIFY(memory->isVisible() && buffer->isVisible() && d.findChild<QSpinBox *>("limit")->isVisible());
        QVERIFY(plenty->text().contains("a clip of 90 seconds is a file of about 20 MB. The size limit does not allow more."));
        shot(&d, "instant");
        d.findChild<QSpinBox *>("limit")->setValue(0);
        QVERIFY(plenty->text().contains("That is almost lossless."));
        memory->setValue(0);
        QVERIFY(plenty->text().contains("recorded at 40"));
        shot(&d, "instant_free");
        memory->setValue(2048);
        d.findChild<QSpinBox *>("limit")->setValue(25);
        how->setCurrentIndex(how->findData("compress"));
        QVERIFY(codec->isVisible() && quality->isVisible() && buffer->isVisible());
        auto *tabs = d.findChild<QTabWidget *>("tabs");
        shot(&d, "video");
        tabs->setCurrentIndex(1);

        click(d.findChild<QPushButton *>("addTrack"));
        d.findChild<QLineEdit *>("trackName")->setText("discord");
        // no application yet: refused, with a reason, and nothing written
        d.accept();
        QVERIFY(d.isVisible());
        QVERIFY(!d.findChild<QLabel *>("error")->text().isEmpty());
        QVERIFY(!QFile::exists(configPath()));
        auto *apps = d.findChild<QComboBox *>("trackApps");
        const QStringList playing = { "discord_media.exe", "firefox.exe" };
        emit d.findChild<RunningApps *>()->updated(playing);
        QCOMPARE(apps->count(), 2);
        QCOMPARE(apps->currentText(), ""); // offered, not chosen
        QCoreApplication::processEvents(); // lays out the new row
        QVERIFY(apps->isVisible() && apps->width() > 100);
        shot(&d, "track");
        apps->showPopup();
        apps->hidePopup();
        auto pick = [&](int i)
        { // as a click in the open list does
            apps->showPopup();
            apps->hidePopup();
            // in case what is really playing has replaced it meanwhile
            emit d.findChild<RunningApps *>()->updated(playing);
            apps->setCurrentIndex(i);
            emit apps->activated(i);
        };
        apps->setEditText("vesktop, disc");
        pick(0);
        QCOMPARE(apps->currentText(), "vesktop, discord_media.exe");
        pick(1);
        pick(1);
        QCOMPARE(apps->currentText(), "vesktop, discord_media.exe, firefox.exe");
        QTest::keyClicks(apps, ", x");
        emit d.findChild<RunningApps *>()->updated({ "firefox.exe" });
        QCOMPARE(apps->currentText(), "vesktop, discord_media.exe, firefox.exe, x");
        apps->setEditText("discord, vesktop");
        d.accept();
        QCOMPARE(d.result(), int(QDialog::Accepted));
        QVERIFY(!d.isVisible()); // in Wine, only with a display

        cb_config c = read();
        QCOMPARE(c.seconds, 90);
        QCOMPARE(c.save_mb, 25);
        QCOMPARE(c.memory_mb, 2048);
        QCOMPARE(c.save_codec, "h264");
        QCOMPARE(c.codec, "av1");
        QCOMPARE(c.save_quality, "small");
        QCOMPARE(c.n_extra, 1);
        QCOMPARE(c.extra[0].name, "discord");
        QCOMPARE(c.extra[0].match, "discord, vesktop");
        QVERIFY(!c.single);
    }

    // Offered only where the processor has to record.
    void lighter()
    {
        SettingsDialog gpu(nullptr, "hevc_nvenc");
        gpu.show();
        QVERIFY(!gpu.findChild<QCheckBox *>("light")->isVisible());
        SettingsDialog d(nullptr, "libx264");
        d.show();
        auto *light = d.findChild<QCheckBox *>("light");
        auto *fps = d.findChild<QSpinBox *>("fps");
        QVERIFY(light->isVisible() && !light->isChecked());
        QCOMPARE(fps->value(), 60);
        light->setChecked(true);
        QCOMPARE(fps->value(), 30);
        light->setChecked(false);
        QCOMPARE(fps->value(), 60);
        light->setChecked(true);
        fps->setValue(60); // which stays
        shot(&d, "lighter");
        d.accept();
        QVERIFY(read().light);
        QCOMPARE(read().fps, 60);
        SettingsDialog again(nullptr, "hevc_nvenc");
        again.show();
        light = again.findChild<QCheckBox *>("light");
        QVERIFY(light->isVisible() && light->isChecked());
        QCOMPARE(again.findChild<QSpinBox *>("fps")->value(), 60);
        light->setChecked(false);
        again.accept();
        QVERIFY(!read().light);
    }

    // Only shown where there is such a card, and off again where it did not work.
    void withoutCuda()
    {
        char path[600], why[256];
        cb_trial_path(path, sizeof path);
        QDir().mkpath(QFileInfo(QString::fromUtf8(path)).path());
#ifndef Q_OS_WIN
        QVERIFY(!SettingsDialog().findChild<QCheckBox *>("noCuda"));
#endif
        qputenv("TROPHY_SHOW_NVIDIA", "1");
        {
            SettingsDialog d;
            d.show();
            auto *box = d.findChild<QCheckBox *>("noCuda");
            QVERIFY(box && !box->isChecked());
            box->setChecked(true);
            shot(&d, "nvidia");
            d.accept();
            QCOMPARE(read().nvidia, "d3d11");
        }
        cb_trial_start(path, true);
        cb_trial_broken(path, "the video was damaged");
        {
            SettingsDialog d;
            auto *box = d.findChild<QCheckBox *>("noCuda");
            QVERIFY(!box->isChecked());
            box->setChecked(true);
            d.accept();
            QVERIFY(!cb_trial_is_broken(path, why, sizeof why)); // once more, as asked
        }
        {
            SettingsDialog d;
            QVERIFY(d.findChild<QCheckBox *>("noCuda")->isChecked());
            d.findChild<QCheckBox *>("noCuda")->setChecked(false);
            d.accept();
            QCOMPARE(read().nvidia, "cuda");
        }
        QFile::remove(QString::fromUtf8(path));
        qunsetenv("TROPHY_SHOW_NVIDIA");
    }

    void keepsWhatItDoesNotShow()
    {
        cb_config c = read();
        const cb_config before = c;
        char err[768] = "";
        QCOMPARE(cb_config_set(&c, "save_effort", "slow", err, sizeof err), 0);
        QCOMPARE(cb_config_set(&c, "save_passes", "4", err, sizeof err), 0);
        QCOMPARE(cb_config_write(&c, configPath().toUtf8(), err, sizeof err), 0);
        SettingsDialog d;
        d.accept();
        QCOMPARE(read().save_effort, "slow");
        QCOMPARE(read().save_passes, 4);
        QCOMPARE(cb_config_write(&before, configPath().toUtf8(), err, sizeof err), 0);
    }

    void shortcut()
    {
        SettingsDialog d;
        d.findChild<QTabWidget *>("tabs")->setCurrentIndex(2);
        d.show();
        auto *keys = d.findChild<QKeySequenceEdit *>("keys");
        auto now = [&]
        {
            return keys->keySequence().toString(QKeySequence::PortableText);
        };
        QCOMPARE(now(), "Alt+F10");

        // Another program's shortcut: only Ctrl gets here, and what was set stays.
        QTest::keyPress(keys, Qt::Key_Control);
        QTest::keyRelease(keys, Qt::Key_Control, Qt::ControlModifier);
        QCOMPARE(now(), "Alt+F10");
        auto *problem = d.findChild<QLabel *>("keysProblem");
        QVERIFY(problem->isVisible() && problem->text().contains("Only Ctrl arrived"));
        shot(&d, "shortcut");

        QTest::keyPress(keys, Qt::Key_Control);
        QTest::keyPress(keys, Qt::Key_F9, Qt::ControlModifier);
        QTest::keyRelease(keys, Qt::Key_F9, Qt::ControlModifier);
        QTest::keyRelease(keys, Qt::Key_Control, Qt::ControlModifier);
        QCOMPARE(now(), "Ctrl+F9");
        QVERIFY(!problem->isVisible());
        // at once a second try replaces the first, not "Ctrl+F9, Ctrl+K"
        QTest::keyClick(keys, Qt::Key_K, Qt::ControlModifier);
        QCOMPARE(now(), "Ctrl+K");

        // what cannot be a shortcut changes nothing
        QTest::keyClick(keys, Qt::Key_S);
        QCOMPARE(now(), "Ctrl+K");
        QTest::keyClick(keys, Qt::Key_Left, Qt::ControlModifier);
        QCOMPARE(now(), "Ctrl+K");

        QTest::keyClick(keys, Qt::Key_Backspace); // none, on purpose
        QCOMPARE(now(), "");
        QTest::keyClick(keys, Qt::Key_F9, Qt::ControlModifier);
        QTest::keyClick(keys, Qt::Key_Return); // Save, as anywhere else
        QCOMPARE(d.result(), int(QDialog::Accepted));
        QCOMPARE(read().shortcut, "Ctrl+F9");
    }

    void names()
    {
        SettingsDialog d;
        d.findChild<QTabWidget *>("tabs")->setCurrentIndex(2);
        d.show();
        auto *name = d.findChild<QLineEdit *>("name");
        auto *example = d.findChild<QLabel *>("example");
        QCOMPARE(name->text(), "{title} {date}_{time}");
        QVERIFY(example->text().startsWith("Counter-Strike/Counter-Strike 20"));
        QVERIFY(example->text().contains("\nTrophy Clip 20"));
        shot(&d, "names");
        name->setText("{titel}");
        QVERIFY(example->text().contains("'{titel}' is not one of"));
        d.accept();
        QVERIFY(d.isVisible() && d.findChild<QLabel *>("error")->text().contains("{titel}"));
        name->setText("Clip ");
        d.findChild<QMenu *>("tokens")->actions().at(4)->trigger();
        QCOMPARE(name->text(), "Clip {year}");
        auto *folders = d.findChild<QComboBox *>("folders");
        folders->setCurrentIndex(folders->findData("app"));
#ifdef Q_OS_WIN
        QVERIFY(example->text().startsWith("hl/Clip 20"));
#else
        QVERIFY(example->text().startsWith("hl_linux/Clip 20"));
#endif
        folders->setCurrentIndex(folders->findData("off"));
        QCOMPARE(example->text(), QDate::currentDate().toString("'Clip 'yyyy'.mp4'"));
        d.accept();
        QCOMPARE(d.result(), int(QDialog::Accepted));
        QCOMPARE(read().name, "Clip {year}");
        QCOMPARE(read().game_folders, "off");
    }

    // Going to Instant and back does not lose what clips are compressed to.
    void instant()
    {
        const char *const codec[] = { "copy", "av1", "copy", "av1" }, *const how[] = { "copy", "compress", "copy", "compress" };
        {
            SettingsDialog d;
            auto *box = d.findChild<QComboBox *>("codec");
            box->setCurrentIndex(box->findData("av1"));
            d.accept();
        }
        for (int i = 0; i < 4; i++)
        {
            SettingsDialog d;
            auto *box = d.findChild<QComboBox *>("how");
            box->setCurrentIndex(box->findData(how[i]));
            d.accept();
            QCOMPARE(read().save_codec, codec[i]);
            SettingsDialog again;
            QCOMPARE(again.findChild<QComboBox *>("how")->currentData().toString(), how[i]);
            QCOMPARE(again.findChild<QComboBox *>("codec")->currentData().toString(), "av1");
        }
    }

#ifndef Q_OS_WIN // there it is the registry, which a test should leave alone
    void startAtLogin()
    {
        QVERIFY(!startsAtLogin());
        {
            SettingsDialog d;
            d.findChild<QCheckBox *>("login")->setChecked(true);
            d.accept();
        }
        QFile f(m_dir.path() + "/autostart/trophy-clips.desktop");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("/test_gui\" --background\n"));
        SettingsDialog d;
        QVERIFY(d.findChild<QCheckBox *>("login")->isChecked());
        d.findChild<QCheckBox *>("login")->setChecked(false);
        d.accept();
        QVERIFY(!startsAtLogin());
    }
#endif

    void pool()
    {
        SettingsDialog d;
        QSignalSpy changed(&d, &SettingsDialog::poolChanged);
        d.findChild<QTabWidget *>("tabs")->setCurrentIndex(1);
        d.show();
        auto *name = d.findChild<QComboBox *>("poolNew");
        auto *add = d.findChild<QPushButton *>("poolAdd");
        for (const char *g : { "factorio", "Hades II.exe", "FACTORIO", "  " })
        {
            name->setEditText(g);
            click(add);
        }
        QCOMPARE(games(), QStringList({ "factorio", "Hades II.exe" }));
        QCOMPARE(changed.count(), 2);

        // the command line adds one behind our back; it must survive
        cb_pool p = {};
        char err[768];
        cb_pool_load(&p, CB_GAME_POOL, err, sizeof err);
        cb_pool_add(&p, "celeste", err, sizeof err);
        cb_pool_save(&p, err, sizeof err);
        cb_pool_free(&p);
        d.findChild<QListWidget *>("poolList")->setCurrentRow(0);
        shot(&d, "audio");
        click(d.findChild<QPushButton *>("poolRemove"));
        QCOMPARE(games(), QStringList({ "Hades II.exe", "celeste" }));
        d.reject(); // pools do not wait for Save
        QCOMPARE(games().size(), 2);
    }

    void singleAndRemove()
    {
        SettingsDialog d;
        d.show();
        d.findChild<QTabWidget *>("tabs")->setCurrentIndex(1);
        QVERIFY(d.findChild<QRadioButton *>("multi")->isChecked());
        click(d.findChild<QPushButton *>("trackRemove"));
        d.findChild<QRadioButton *>("single")->setChecked(true);
        shot(&d, "single");
        d.accept();
        cb_config c = read();
        QVERIFY(c.single);
        QCOMPARE(c.n_extra, 0);
        QCOMPARE(c.seconds, 90); // the rest is left alone
    }

    void report()
    {
        QCOMPARE(withoutNames("saved C:\\Users\\Jo Doe\\Videos\\a.mp4 and c:/users/jo doe/x, Jo Doe; Major", "C:/Users/Jo Doe", "Jo Doe"),
                 QString("saved ~\\Videos\\a.mp4 and ~/x, (name); Major"));
        QDir().mkpath(QFileInfo(recorderLogPath()).path());
        QFile f(recorderLogPath());
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(("the screen is on Some GPU\r\nerror: no space in " + QDir::homePath() + "/Videos\r\n").toUtf8());
        f.close();
        // An evening: a clip that worked, one that waited, and then the computer went off.
        static const char evening[] =
            "2026-12-28 20:00:00.000 recorder: Trophy 0.1.5 starts recording\n"
            "2026-12-28 20:00:00.100 recorder: reading frames from Some Card (some driver), OpenGL ES 3.2\n"
            "2026-12-28 20:00:30.000 recorder: memory: Trophy has 2.1 GB, 0.0 of it swapped out (1.5 recorded, 0.0 in 0 clips being saved or waiting); 20.0 of 32.0 GB free, swap 8.0 of 8.0 GB free\n"
            "2026-12-28 20:00:30.000 recorder: work: 120.0 frames a second, 118.5 of them new, 3 left out so far, the slowest took 9 ms; processor: Trophy 0.12 threads, all programs 40%; 512.0 GB free for clips\n"
            "2026-12-28 20:10:00.000 recorder: clip 1: asked for; 60.5 s, 1500 MB in memory, at most 100 MB as a file; 0 before it; cutting took 3 ms; called 'Some Game' in 'Some Game'\n"
            "2026-12-28 20:10:00.100 recorder: clip 1: it is its turn after 0.1 s; 0 more waiting; 8 threads for it\n"
            "2026-12-28 20:10:09.000 recorder: try 1: libx265, crf 23, preset medium, at most 99.0 MB, decoding on the processor; 280 s left of 300\n"
            "2026-12-28 20:10:20.000 recorder: clip 2: asked for; 20.0 s, 500 MB in memory, at most 0 MB as a file; 1 before it; cutting took 3 ms; called 'Some Game' in 'Some Game'\n"
            "2026-12-28 20:12:00.000 recorder: saved /secret/place/a.mp4: 98.7 MB, from 1500.0 MB in memory, in 119.0 s\n"
            "2026-12-28 20:12:00.100 recorder: clip 1: finished after 119.9 s of work, 120.0 s after it was asked for; giving back its memory took 90 ms\n"
            "2026-12-28 20:12:00.100 recorder: clip 2: it is its turn after 100.1 s; 0 more waiting; 8 threads for it\n"
            "2026-12-28 20:12:00.200 recorder: 1 clips are not done; going on with them as finish-77\n"
            "2026-12-28 20:12:00.300 recorder: the recorder ended\n"
            "2026-12-28 20:12:00.400 recorder: Trophy 0.1.5 starts recording\n"
            "2026-12-28 20:12:00.450 recorder: reading frames from Some Card (some driver), OpenGL ES 3.2\n"
            "2026-12-28 20:12:00.500 recorder: clip 1: asked for; 30.0 s, 700 MB in memory, at most 0 MB as a file; 0 before it; cutting took 3 ms; called 'Other Game' in 'Other Game'\n"
            "2026-12-28 20:12:00.600 finish-77: saved /secret/place/b.mp4: 33.3 MB, from 500.0 MB in memory, in 50.0 s\n"
            "2026-12-28 20:12:00.700 finish-77: clip 2: finished after 50.0 s of work, 150.0 s after it was asked for; giving back its memory took 9 ms\n"
            "2026-12-28 20:12:01.000 recorder: warning: fell behind; skipped 3 frames\n"
            "2026-12-28 20:12:05.000 recorder: warning: fell behind; skipped 30 frames\n"
            "2026-12-28 20:12:06.000 recorder: error: crashed: signal 11 (bad memory) at (nil), in the thread save\n"
            "trophy-clips(+0x834e) [0x560f20c4634e]\n";
        char diary[600];
        cb_diary_path(diary, sizeof diary, false);
        QFile e(QString::fromUtf8(diary));
        QVERIFY(e.open(QIODevice::WriteOnly));
        e.write(QByteArray(evening).replace("HOME", QDir::homePath().toUtf8()));
        e.close();
        QString r = problemReport("window text", "buffered_seconds=3\ndir=/secret/place\njobs=1 done"), why;
        r.replace(QRegularExpression(" +"), " ");
        QVERIFY(r.startsWith("TROPHY REPORT"));
        for (const char *title : { "THIS COMPUTER", "WHAT THE RECORDER USES", "RIGHT NOW", "WHAT WENT WRONG", "CLIPS", "MEMORY AND WORK", "SETTINGS", "WHAT HAPPENED" })
            QVERIFY2(r.contains(QString("====\n") + title), title);
        QVERIFY(r.contains("\nProcessor: ") && r.contains("window text") && r.contains("jobs=1 done"));
        QVERIFY(r.contains("====\nreading frames from Some Card"));
        QVERIFY(r.contains("\n1 2026-12-28 20:10:00 60.5 s 1500 MB 100 MB 0 0.1 s 119.9 s 1 98.7 MB finished Some Game\n"));
        QVERIFY(r.contains("\n2 2026-12-28 20:10:20 20.0 s 500 MB none 1 100.1 s 50.0 s 0 33.3 MB finished Some Game\n"));
        QVERIFY(r.contains("\n1 2026-12-28 20:12:00 30.0 s 700 MB none 0 0 waiting Other Game\n"));
        QVERIFY(r.contains("\n2026-12-28 20:00:30 2.1 0.0 1.5 0.0 0 20.0 8.0 120.0 118.5 3 9 0.12 40 512.0"));
        QVERIFY(r.contains("fell behind; skipped 3 frames (2 times, until 2026-12-28 20:12:05)"));
        QVERIFY(r.contains("error: crashed: signal 11 (bad memory) at (nil), in the thread save\n trophy-clips(+0x834e)"));
        QVERIFY(r.contains("Some GPU\nerror: no space in ~/Videos"));
        QVERIFY(r.contains(" saved (folder)/a.mp4: 98.7 MB, from "));
        QVERIFY(!r.contains(QDir::homePath()) && !r.contains("secret") && r.contains("dir = (left out)"));
        QString path = saveReport(r, m_dir.path() + "/Documents", &why);
        QVERIFY2(path.endsWith(".log") && QFileInfo(path).size() > 1000, qPrintable(why));
        QVERIFY(saveReport(r, path + "/x", &why).isEmpty() && !why.isEmpty());
        QFile::remove(recorderLogPath());
        QFile::remove(QString::fromUtf8(diary));
    }

    void windowWithoutRecorder()
    {
        Window w;
        w.show();
        QTest::qWait(400);
        shot(&w, "idle");
        QVERIFY(!w.findChild<QPushButton *>("save")->isEnabled());
        QCOMPARE(w.findChild<QSpinBox *>("seconds")->value(), 90);
        QCOMPARE(w.findChild<QSpinBox *>("mb")->value(), 25);
        QCOMPARE(w.findChild<QLabel *>("state")->text(), "Not recording");

        // More than the buffer has can be typed, and the window says why that is too much.
        auto *seconds = w.findChild<QSpinBox *>("seconds");
        seconds->selectAll();
        QTest::keyClicks(seconds, "120");
        QVERIFY(seconds->text().startsWith("120"));
        QTest::keyClick(seconds, Qt::Key_Return);
        QCOMPARE(seconds->value(), 90);
        QVERIFY(w.findChild<QLabel *>("message")->text().contains("last 90 seconds"));
        seconds->selectAll();
        QTest::keyClicks(seconds, "12");
        QTest::keyClick(seconds, Qt::Key_Return);
        QCOMPARE(seconds->value(), 12);

        auto *log = w.findChild<QPushButton *>("shareLog");
        QVERIFY(log->isVisible());
#ifndef Q_OS_WIN // where the folder cannot be another one
        QFile dirs(m_dir.path() + "/user-dirs.dirs");
        QVERIFY(dirs.open(QIODevice::WriteOnly));
        dirs.write(("XDG_DOCUMENTS_DIR=\"" + m_dir.path() + "/Papers\"\n").toUtf8());
        dirs.close();
        QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation), m_dir.path() + "/Papers");
        QDesktopServices::setUrlHandler("file", this, "opened");
        click(log);
        QTRY_COMPARE(m_opened, m_dir.path() + "/Papers");
        QDesktopServices::unsetUrlHandler("file");
        QCOMPARE(QDir(m_opened).entryList({ "*.log" }).size(), 1);
        QVERIFY(w.findChild<QLabel *>("message")->text().contains("Nothing was sent"));
        shot(&w, "log");
#endif
    }

    // As the installer asks for it: also with the window open, which only hides if somebody closes it.
    void quits()
    {
        Window w;
        w.show();
        QFile f(quitPath());
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();
        QTimer late;
        late.setSingleShot(true);
        connect(&late, &QTimer::timeout, qApp, []
        {
            QCoreApplication::exit(7);
        });
        late.start(5000);
        QCOMPARE(qApp->exec(), 0);
        QVERIFY(!QFile::exists(quitPath()));
    }

    // A clip saved with the shortcut cannot be written, and later it can.
    void windowTellsOfTrouble()
    {
        char err[256];
        intptr_t fd = cb_ipc_listen(err, sizeof err);
        QVERIFY2(fd >= 0, err);
        std::atomic_bool stop = false, full = true;
        std::thread server([&]
        {
            cb_events_init();
            while (!stop)
                if (cb_events_wait(fd, 50) & CB_EV_CLIENT)
                    cb_ipc_serve(fd, [](void *ud, const char *, char *reply, size_t n)
                    {
                        snprintf(reply, n, "ok\nbuffered_seconds=3.0\nbuffer_seconds=60\nbuffer_mb=9\n"
                                           "encoder=x\nsize=640x360\ntrouble=%s\nshortcut=\n",
                                 *static_cast<std::atomic_bool *>(ud) ? "cannot write x: full" : "");
                    }, &full);
        });
        {
            Window w;
            w.show();
            auto *message = w.findChild<QLabel *>("message");
            QTRY_COMPARE(message->text(),
                         "cannot write x: full. The clip is kept in memory until that works.");
            shot(&w, "trouble");
            full = false;
            QTRY_COMPARE(message->text(), "The clip could be written after all.");
        }
        stop = true;
        server.join();
        cb_ipc_close(fd);
    }

    // Another recorder shares the graphics card.
    void windowTellsOfAnotherRecorder()
    {
        char err[256];
        intptr_t fd = cb_ipc_listen(err, sizeof err);
        QVERIFY2(fd >= 0, err);
        std::atomic_bool stop = false, there = false;
        std::thread server([&]
        {
            cb_events_init();
            while (!stop)
                if (cb_events_wait(fd, 50) & CB_EV_CLIENT)
                    cb_ipc_serve(fd, [](void *ud, const char *, char *reply, size_t n)
                    {
                        snprintf(reply, n, "ok\nbuffered_seconds=3.0\nbuffer_seconds=60\nbuffer_mb=9\n"
                                           "encoder=x\nsize=640x360\ntrouble=\nshortcut=\nalso_recording=%s\n",
                                 *static_cast<std::atomic_bool *>(ud) ? "gpu-screen-recorder" : "");
                    }, &there);
        });
        {
            Window w;
            w.show();
            auto *message = w.findChild<QLabel *>("message");
            QTRY_VERIFY(w.findChild<QLabel *>("state")->text().startsWith("Recording"));
            QCOMPARE(message->text(), "");
            there = true;
            QTRY_VERIFY(message->text().startsWith("Another program is recording or streaming, too: gpu-screen-recorder."));
            shot(&w, "another");
            there = false;
            QTRY_COMPARE(message->text(), "");
        }
        stop = true;
        server.join();
        cb_ipc_close(fd);
    }

#ifdef Q_OS_WIN
    // From a server of its own, signed with a key that is only for this: packaging/windows/sign.sh made the line.
    void updates()
    {
        QVERIFY(newerVersion("0.2.1", "0.2.0") && newerVersion("0.10.0", "0.9.9") && !newerVersion("0.2.0", "0.2.0") && !newerVersion("0.1.9", "0.2.0"));
        QVERIFY(!newerVersion("9.9", "0.2.0") && !newerVersion("9.9.9/..", "0.2.0") && !newerVersion("09.9.9", "0.2.0") && !newerVersion("", "0.2.0"));
        const QByteArray key = QByteArray::fromHex("b0511b8107c053e5d6a9a4ad4d77c78ce613aee6a5559cdcad6dda62e0a90af66130baa9738b5cdbfb4db6fa401d239c4a75c5c26505db272cc6084e61b6c061");
        const QByteArray note = "trophy-clips 99.0.0 20 81c04cfc93a28936fbead8f7173f901b109f4311f98659e9372bd785f6e10e37\n"
                                "yIP6H2axZloiezhh3wTonkjszXBHLi6xcHDg8BRClVSTRv0w/nTpYgVZOtc47q1lCnqgIKy6JXPzGvLe41+oVw==\n";
        QCOMPARE(noteFrom(note, key).version, "99.0.0");
        QCOMPARE(noteFrom(QByteArray(note).replace("99.0.0", "99.0.1"), key).version, "");
        QCOMPARE(noteFrom(note, updateKey()).version, ""); // somebody else's
        QCOMPARE(noteFrom("", key).version, "");
        QCOMPARE(noteFrom(note.left(note.indexOf('\n') + 1), key).version, "");

        QMap<QByteArray, QByteArray> files{ { "/setup", "not a real installer" }, { "/note",
                                                                                    note } };
        QByteArray asked;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QByteArray at = "http://127.0.0.1:" + QByteArray::number(server.serverPort());
        files["/latest"] = "{\"tag_name\":\"v99.0.0\",\"draft\":false,\"prerelease\":false,\"assets\":["
                           "{\"name\":\"trophy-clips-setup-99.0.0.exe\",\"browser_download_url\":\"" +
                           at + "/setup\"},"
                                "{\"name\":\"trophy-clips-setup-99.0.0.exe.sig\",\"browser_download_url\":\"" +
                           at + "/note\"}]}";
        QCOMPARE(releaseFrom(files["/latest"]).version, "99.0.0");
        QCOMPARE(releaseFrom(QByteArray(files["/latest"]).replace("\"prerelease\":false", "\"prerelease\":true")).version, "");
        QCOMPARE(releaseFrom(QByteArray(files["/latest"]).replace(".sig", ".txt")).version, ""); // as long as it is not signed
        QCOMPARE(releaseFrom("nonsense").version, "");
        connect(&server, &QTcpServer::newConnection, this, [&]
        {
            QTcpSocket *s = server.nextPendingConnection();
            connect(s, &QTcpSocket::readyRead, s, [&, s]
            {
                const QByteArray path = s->readAll().split(' ').value(1);
                asked += path;
                s->write(files.contains(path) ? "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + QByteArray::number(files[path].size()) + "\r\n\r\n" + files[path]
                                              : QByteArray("HTTP/1.1 404 No\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"));
                s->disconnectFromHost();
            });
        });
        qputenv("TROPHY_UPDATE_URL", at + "/latest");
        const QString folder = QFileInfo(recorderLogPath()).path() + "/update", setup = folder + "/trophy-clips-setup-99.0.0.exe";

        { // not from us
            Updater u;
            u.look();
            QTRY_VERIFY(u.said().contains("is not signed by"));
            QVERIFY(u.ready().isEmpty() && !asked.contains("/setup"));
        }
        files["/setup"] = "a changed installer!"; // just as long
        {
            Updater u(nullptr, key);
            u.look();
            QTRY_VERIFY(u.said().contains("arrived damaged"));
            QVERIFY(u.ready().isEmpty() && !QFile::exists(setup) && !QFile::exists(setup + ".part"));
        }
        files["/setup"] = "not a real installer, but a longer one";
        {
            Updater u(nullptr, key);
            u.look();
            QTRY_VERIFY(u.said().contains("could not be downloaded"));
            QVERIFY(!QFile::exists(setup) && !QFile::exists(setup + ".part"));
        }
        files["/setup"] = "not a real installer";
        QString why;
        {
            Updater u(nullptr, key);
            u.look();
            QTRY_COMPARE(u.ready(), "99.0.0");
            QVERIFY(QFile::exists(setup) && QFile::exists(setup + ".sig"));
            // while something is recorded it does not install
            char err[256];
            const intptr_t fd = cb_ipc_listen(err, sizeof err);
            QVERIFY2(fd >= 0, err);
            std::atomic_bool stop = false;
            std::thread recorder([&]
            {
                cb_events_init();
                while (!stop)
                    if (cb_events_wait(fd, 50) & CB_EV_CLIENT)
                        cb_ipc_serve(fd, [](void *, const char *, char *reply, size_t n)
                        {
                            snprintf(reply, n, "ok\nbuffered_seconds=3.0\nbuffer_seconds=60\nencoder=x\nsize=640x360\n");
                        }, nullptr);
            });
            const bool installed = u.install(false, &why), started = u.installAtStart(true);
            stop = true;
            recorder.join();
            cb_ipc_close(fd);
            QVERIFY(!installed && !started && why.contains("is recording"));
            QVERIFY(!QFile::exists(folder + "/tried"));
        }
        { // it is still there the next time, and does not have to be fetched again
            asked.clear();
            Updater u(nullptr, key);
            QCOMPARE(u.ready(), "99.0.0");
            u.look();
            QTRY_VERIFY(u.said().contains("is ready"));
            QCOMPARE(asked, "/latest");
            // this one is no program, so it does not start; and it is not tried by itself twice
            QVERIFY(!u.installAtStart(true) && QFile::exists(folder + "/tried"));
            QVERIFY(Updater::updated().isEmpty());
        }
        { // somebody changed it on the drive
            QFile f(setup);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("a changed installer!") == 20);
            f.close();
            Updater u(nullptr, key);
            QVERIFY(u.ready().isEmpty() && !QFile::exists(setup) && !QFile::exists(setup + ".sig"));
            QVERIFY(!u.install(false, &why) && why.contains("gone or damaged"));
        }
        files.remove("/latest");
        {
            Updater u(nullptr, key);
            u.look();
            QTRY_VERIFY(u.said().contains("could not be asked"));
        }
        { // the first time after an update
            QDir().mkpath(folder);
            QFile f(folder + "/tried");
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(TROPHY_VERSION) > 0);
            f.close();
            QCOMPARE(Updater::updated(), TROPHY_VERSION);
            QVERIFY(Updater::updated().isEmpty() && !QFile::exists(folder));
        }
        qunsetenv("TROPHY_UPDATE_URL");
    }
#endif

    void screenSize()
    {
        QCOMPARE(screenPixels(QSize(2048, 1152), 2, 1.25), QSize(2560, 1440)); // Wayland at 125%
        QCOMPARE(screenPixels(QSize(1920, 1080), 2, 2), QSize(3840, 2160));
        QCOMPARE(screenPixels(QSize(2560, 1440), 1, 1), QSize(2560, 1440));
        QCOMPARE(screenPixels(QSize(2048, 1152), 1.25, 1.25), QSize(2560, 1440)); // Windows
        QCOMPARE(screenPixels(QSize(1920, 1080), 2, 1), QSize(3840, 2160));       // a window on another screen
        // What is recorded counts, whatever Qt says of the screen.
        auto text = [](QSize recorded)
        {
            SettingsDialog d(nullptr, "x", nullptr, recorded);
            d.findChild<QSpinBox *>("fps")->setValue(120);
            return d.findChild<QLabel *>("plenty")->text();
        };
        QVERIFY(text(QSize(2560, 1440)) != text(QSize(4096, 2304)));
    }

    void startsAgain()
    {
        qputenv("TROPHY_RECORDER", QCoreApplication::applicationFilePath().toUtf8());
        QFile::remove(runsPath());
        Window w; // only the tray icon, as after logging in
        auto *message = w.findChild<QLabel *>("message"), *state = w.findChild<QLabel *>("state");
        auto *toggle = w.findChild<QPushButton *>("toggle");
        auto badge = [&w]
        {
            return w.windowIcon().pixmap(64).toImage().pixelColor(48, 48);
        };
        auto *old = w.findChild<QLabel *>("old");
        QTRY_COMPARE(old->text(), "Finishing 2 clips you saved: 40%");
        QTRY_COMPARE(old->text(), "Finishing a clip you saved: 40%");
        QTRY_COMPARE_WITH_TIMEOUT(old->text(), "The clips you saved are done.", 20000);
        w.startOrStop();
        QTRY_COMPARE_WITH_TIMEOUT(state->text(), "Recording 640×360 (x)", 8000);
        QVERIFY(badge().red() < 230 && w.notice().isEmpty());

        QTRY_COMPARE_WITH_TIMEOUT(state->text(), "Starting again", 8000);
        QVERIFY(message->text().contains("stopped unexpectedly at"));
        QCOMPARE(toggle->text(), "Stop recording");
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("was started again"), 15000);
        QCOMPARE(runs(), 3);
        QCOMPARE(w.notice(), message->text());
        QTRY_COMPARE(badge(), QColor(255, 190, 40));
        w.show();
        w.activateWindow();
        auto *all = w.centralWidget(); // no text is cut off, although there are two
        QTRY_VERIFY(old->isVisible() && all->layout()->totalHeightForWidth(all->width()) <= all->height());
        shot(&w, "again");
        QTRY_VERIFY(w.notice().isEmpty());
        QTRY_VERIFY(badge() != QColor(255, 190, 40));

        // Not when it is meant to end, by us or by somebody else.
        click(toggle);
        QTRY_COMPARE_WITH_TIMEOUT(state->text(), "Not recording", 8000);
        QTest::qWait(1500);
        QCOMPARE(runs(), 3);
        click(toggle);
        QTRY_COMPARE_WITH_TIMEOUT(message->text(), "Recording was stopped.", 8000);
        QTest::qWait(1500);
        QCOMPARE(runs(), 4);
        QCOMPARE(toggle->text(), "Start recording");

        // Nor when somebody ends it by force; but clips that wait are finished.
#ifdef Q_OS_LINUX
        if (QVersionNumber::fromString(QSysInfo::kernelVersion()) < QVersionNumber(6, 15))
            QSKIP("this kernel does not tell how a program ended");
#endif
        w.hide();
        click(toggle);
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("so it stays off"), 8000);
        QCOMPARE(w.notice(), message->text());
        QCOMPARE(state->text(), "Not recording");
        QTRY_COMPARE_WITH_TIMEOUT(old->text(), "Finishing 2 clips you saved: 40%", 8000);
        QTest::qWait(3000);
        QCOMPARE(runs(), 5);
        QCOMPARE(toggle->text(), "Start recording");
        qunsetenv("TROPHY_RECORDER");
    }
};

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "run"))
        return fakeRecorder();
    if (argc > 1 && !strcmp(argv[1], "finish"))
        return fakeFinisher();
    QApplication app(argc, argv);
    TestGui t;
    return QTest::qExec(&t, argc, argv);
}
#include "test_gui.moc"
