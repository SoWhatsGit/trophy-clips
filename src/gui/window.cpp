// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/window.h"
#include "gui/core.h"
#include "gui/settings.h"
#ifdef Q_OS_WIN
#include "gui/update.h"
#endif

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMimeData>
#include <QMessageBox>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTime>
#include <QUrl>
#include <QVBoxLayout>
#include <functional>

// How much to save. More than the buffer holds can be typed, or it would seem broken; it
// becomes the most there is, and `tooLong` tells why.
class LengthBox : public QSpinBox
{
public:
    std::function<void()> tooLong;

protected:
    QValidator::State validate(QString &text, int &pos) const override
    {
        QValidator::State s = QSpinBox::validate(text, pos);
        return s == QValidator::Invalid && isTooLong(text) ? QValidator::Intermediate : s;
    }
    void fixup(QString &text) const override
    {
        if (!isTooLong(text))
            return QSpinBox::fixup(text);
        text = textFromValue(maximum()) + suffix();
        if (tooLong)
            tooLong();
    }

private:
    bool isTooLong(QString text) const
    {
        bool ok;
        int n = locale().toInt(text.remove(suffix().trimmed()).trimmed(), &ok);
        return ok && n > maximum() && n < 100000;
    }
};

QString configPath()
{
    char dir[512];
    cb_config_dir(dir, sizeof dir);
    return QString::fromUtf8(dir) + "/config";
}

QString recorderLogPath()
{
    char dir[512];
    cb_state_dir(dir, sizeof dir);
    return QString::fromUtf8(dir) + "/recorder.log";
}

QString revealPath()
{
    return QFileInfo(recorderLogPath()).path() + "/show-window";
}
QString quitPath()
{
    return QFileInfo(recorderLogPath()).path() + "/quit";
}

static QString program(const QString &name)
{
    QString beside = QCoreApplication::applicationDirPath() + '/' + name;
#ifdef Q_OS_WIN
    beside += ".exe";
#endif
    return QFileInfo::exists(beside) ? beside : QStandardPaths::findExecutable(name);
}

QString recorderProgram()
{
    if (qEnvironmentVariableIsSet("TROPHY_RECORDER"))
        return qEnvironmentVariable("TROPHY_RECORDER");
    QString p = program("trophy-clips");
    return p.isEmpty() ? QStringLiteral("trophy-clips") : p;
}

QString shareProgram()
{
    return program("trophy-clips-share");
}

// badge: something happened that the window tells more about.
static QIcon dot(bool recording, bool badge)
{
    QIcon icon;
    for (int size : { 16, 22, 32, 64, 128 })
    {
        QPixmap p(size, size);
        p.fill(Qt::transparent);
        QPainter g(&p);
        g.setRenderHint(QPainter::Antialiasing);
        g.setPen(Qt::NoPen);
        g.setBrush(recording ? QColor(220, 50, 47) : QColor(140, 140, 140));
        g.drawEllipse(QRectF(size * .14, size * .14, size * .72, size * .72));
        if (badge)
        {
            g.setCompositionMode(QPainter::CompositionMode_Clear);
            g.drawEllipse(QRectF(size * .48, size * .48, size * .52, size * .52));
            g.setCompositionMode(QPainter::CompositionMode_SourceOver);
            g.setBrush(QColor(255, 190, 40));
            g.drawEllipse(QRectF(size * .54, size * .54, size * .42, size * .42));
        }
        g.end();
        icon.addPixmap(p);
    }
    return icon;
}

Window::Window()
{
    qRegisterMetaType<Status>();
    setWindowTitle("Trophy");
    auto *w = new QWidget;
    auto *box = new QVBoxLayout(w);

    m_state = new QLabel;
    m_state->setObjectName("state");
    m_amount = new QLabel;
    m_buffer = new QProgressBar;
    m_buffer->setTextVisible(false);
    m_toggle = new QPushButton;
    m_toggle->setObjectName("toggle");
    auto *settings = new QPushButton(tr("Settings…"));
    settings->setObjectName("settings");
    auto *top = new QHBoxLayout;
    top->addWidget(m_state, 1);
    top->addWidget(m_toggle);
    top->addWidget(settings);
    box->addLayout(top);
    box->addWidget(m_buffer);
    box->addWidget(m_amount);
    box->addSpacing(8);

    auto *seconds = new LengthBox;
    seconds->tooLong = [this]
    {
        say(tr("Trophy keeps the last %1 seconds. For more, raise the clip length in the settings.").arg(m_seconds->maximum()));
    };
    m_seconds = seconds;
    m_seconds->setObjectName("seconds");
    m_seconds->setRange(1, 3600);
    m_seconds->setSuffix(tr(" seconds"));
    m_limit = new QCheckBox(tr("Under"));
    m_limit->setObjectName("limit");
    m_mb = new QSpinBox;
    m_mb->setObjectName("mb");
    m_mb->setRange(1, 100000);
    m_mb->setSuffix(tr(" MB"));
    m_save = new QPushButton(tr("Save clip"));
    m_save->setObjectName("save");
    m_save->setDefault(true);
    auto *row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("The last")));
    row->addWidget(m_seconds);
    row->addWidget(m_limit);
    row->addWidget(m_mb);
    row->addStretch(1);
    row->addWidget(m_save);
    box->addLayout(row);

    m_progress = new QProgressBar;
    m_progress->setFormat(tr("Compressing, %p%"));
    m_progress->hide();
    box->addWidget(m_progress);
    m_old = new QLabel;
    m_old->setObjectName("old");
    m_old->setWordWrap(true);
    m_old->hide();
    box->addWidget(m_old);
    m_message = new QLabel;
    m_message->setObjectName("message");
    m_message->setWordWrap(true);
    m_message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_show = new QPushButton(tr("Open folder"));
    m_show->hide();
    auto *last = new QHBoxLayout;
    last->addWidget(m_message, 1);
    last->addWidget(m_show);
    m_share = new QPushButton(tr("Trim and share…"));
    m_share->setObjectName("shareClip");
    m_share->setVisible(!shareProgram().isEmpty());
    last->addWidget(m_share);
    box->addLayout(last);
    box->addStretch(1);
    m_updateRow = new QWidget;
    m_updateRow->setObjectName("update");
    m_updateText = new QLabel;
    m_updateText->setObjectName("updateText");
    m_updateText->setWordWrap(true);
    m_updateText->setOpenExternalLinks(true);
    m_updateNow = new QPushButton(tr("Update now"));
    m_updateNow->setObjectName("updateNow");
    auto *update = new QHBoxLayout(m_updateRow);
    update->setContentsMargins(0, 0, 0, 0);
    update->addWidget(m_updateText, 1);
    update->addWidget(m_updateNow);
    m_updateRow->hide();
    box->addWidget(m_updateRow);
    connect(m_updateNow, &QPushButton::clicked, this, &Window::updateNow);
    auto *log = new QPushButton(tr("Share log"));
    log->setObjectName("shareLog");
    log->setToolTip(tr("Something is wrong? This makes a file for whoever helps you, in your Documents folder. Nothing is sent."));
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(log);
    bottom->addStretch(1);
    box->addLayout(bottom);
    setCentralWidget(w);
    resize(480, 230);

    connect(m_limit, &QCheckBox::toggled, m_mb, &QWidget::setEnabled);
    connect(m_save, &QPushButton::clicked, this, &Window::save);
    connect(m_toggle, &QPushButton::clicked, this, &Window::startOrStop);
    connect(settings, &QPushButton::clicked, this, &Window::openSettings);
    connect(log, &QPushButton::clicked, this, &Window::report);
    connect(m_share, &QPushButton::clicked, this, &Window::openShare);
    connect(m_show, &QPushButton::clicked, this, [this]
    {
        showInFolder(m_clip);
    });

    // The icon never shows pop-ups: nothing may cover the screen.
    auto *menu = new QMenu(this);
    m_traySave = menu->addAction(tr("Save clip"), this, &Window::save);
    m_trayToggle = menu->addAction(QString(), this, &Window::startOrStop);
    menu->addSeparator();
    menu->addAction(tr("Open Trophy"), this, &Window::reveal);
    if (!shareProgram().isEmpty())
        menu->addAction(tr("Trim and share…"), this, &Window::openShare);
    menu->addAction(tr("Settings…"), this, &Window::openSettings);
    menu->addAction(tr("Share log"), this, &Window::report)->setObjectName("report");
    menu->addAction(tr("Quit"), this, &Window::quit);
    m_tray.setContextMenu(menu);
    connect(&m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r)
    {
        if (r != QSystemTrayIcon::Trigger)
            return;
        if (isVisible() && !isMinimized())
            hide();
        else
            reveal();
    });

    m_link = new Link;
    m_link->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_link, &QObject::deleteLater);
    connect(&m_poll, &QTimer::timeout, m_link, &Link::poll);
    connect(&m_poll, &QTimer::timeout, this, [this]
    { // somebody started us again
        if (QFile::remove(revealPath()))
            reveal();
        if (QFile::remove(quitPath()))
        {                             // --quit has asked already
            QCoreApplication::exit(); // not quit(), which the open window would refuse
        }
    });
    connect(this, &Window::requestSave, m_link, &Link::save);
    connect(this, &Window::requestStop, m_link, &Link::stop);
    connect(this, &Window::requestReloadPools, m_link, &Link::reloadPools);
    connect(m_link, &Link::status, this, &Window::onStatus);
    connect(m_link, &Link::saveProgress, this, [this](int percent)
    {
        if (m_status.trouble.isEmpty())
            say(QString());
        m_progress->setValue(percent);
        m_progress->show();
    });
    connect(m_link, &Link::saveDone, this, [this](const QString &path)
    {
        m_progress->hide();
        m_clip = path;
        QFileInfo f(path);
        QString text = tr("Saved %1 (%2 MB)").arg(f.fileName()).arg(f.size() / 1e6, 0, 'f', 1);
        if (m_asked > 0 && f.size() > m_asked * 1000000LL)
            text += tr(". That is as small as it gets at full resolution; try fewer seconds.");
        say(text, true);
    });
    connect(m_link, &Link::saveFailed, this, [this](const QString &why)
    {
        LOGN("told that a clip was not saved: %s", why.toUtf8().constData());
        m_progress->hide();
        say(why);
    });
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, [this]
    {
        if (!m_status.running) // or somebody else has started it
            launch();
    });
    m_thread.start();
    m_poll.start(250);

    readDefaults();
    onStatus(Status());
    m_known = false;
    m_tray.show();
    finishOld();
#ifdef Q_OS_WIN
    const QString now = Updater::updated();
    if (!now.isEmpty())
    {
        LOGN("this version was installed as an update");
        m_updateText->setText(tr("Trophy was updated to %1. <a href=\"https://github.com/SoWhatsGit/trophy-clips/releases/tag/v%1\">What is new?</a>").arg(now));
        m_updateNow->hide();
        m_updateRow->show();
    }
    if (Updater::possible())
    {
        m_updater = new Updater(this);
        connect(m_updater, &Updater::changed, this, &Window::showUpdate);
        showUpdate();
    }
#endif
}

// A new version that is ready. While something is recorded it can only wait.
void Window::showUpdate()
{
#ifdef Q_OS_WIN
    if (!m_updater || m_updater->ready().isEmpty())
        return;
    const bool idle = !m_status.running && !m_started && !m_retry.isActive() && !m_status.left;
    m_updateText->setText(idle ? tr("Trophy %1 is ready.").arg(m_updater->ready())
                               : tr("Trophy %1 is ready. It is never installed while you record: stop recording first, or just open Trophy again later.").arg(m_updater->ready()));
    m_updateNow->setEnabled(idle);
    m_updateNow->show();
    m_updateRow->show();
#endif
}

void Window::updateNow()
{
#ifdef Q_OS_WIN
    QString why;
    if (m_updater->install(false, &why))
        QCoreApplication::exit(); // the installer waits for that, and starts the new version
    else
        say(tr("Not updated: %1").arg(why));
    showUpdate();
#endif
}

Window::~Window()
{
    m_poll.stop();
    m_thread.quit();
    m_thread.wait();
    cb_watch_close(m_watch);
}

void Window::readDefaults()
{
    cb_config c;
    char err[768];
    cb_config_defaults(&c);
    if (cb_config_load(&c, configPath().toUtf8(), 1, err, sizeof err))
        say(QString::fromUtf8(err));
    m_seconds->setMaximum(c.seconds);
    m_seconds->setValue(c.seconds);
    m_limit->setChecked(c.save_mb > 0);
    m_mb->setEnabled(c.save_mb > 0);
    m_mb->setValue(c.save_mb > 0 ? c.save_mb : 250);
}

void Window::say(const QString &text, bool file)
{
    m_message->setText(text);
    m_show->setVisible(file);
    fit();
}

// Long texts would be cut off: the window grows for them.
void Window::fit()
{
    QWidget *w = centralWidget();
    w->layout()->activate();
    const int more = w->layout()->totalHeightForWidth(w->width()) - w->height();
    if (more > 0 && !isMaximized() && !isFullScreen())
        resize(width(), height() + more);
}

// The recorder's log ends with the reason if it gave up.
QString Window::lastError() const
{
    QFile f(recorderLogPath());
    QString last;
    if (f.open(QIODevice::ReadOnly))
        for (const QByteArray &line : f.readAll().split('\n'))
            if (line.startsWith("error: "))
                last = QString::fromUtf8(line.mid(7));
    // A long path would push the actual problem out of sight.
    return last.replace(configPath() + ": ", tr("Problem in the settings file, "));
}

void Window::onStatus(const Status &s)
{
    bool was = m_status.running;
    // Gone, although nobody asked for it; or it never came up.
    if (m_started && !s.running && (was || m_since.elapsed() > 3000))
    {
        m_started = false;
        recorderGone();
    }
    if (m_started && s.recording && !m_seen)
    {
        m_seen = true;
        if (!m_gone.isEmpty())
        {
            QString text = tr("%1 It was started again; what was in memory is gone.").arg(m_gone);
            m_gone.clear();
            say(text);
            notify(text);
        }
    }
    if (s.recording && m_since.isValid() && m_since.elapsed() > 60000)
        m_tries = 0;
    if (s.recording && s.seconds != m_seconds->maximum())
    {
        bool all = m_seconds->value() == m_seconds->maximum();
        m_seconds->setMaximum(s.seconds);
        if (all)
            m_seconds->setValue(s.seconds);
    }
    // Also about clips saved with the shortcut, which nobody would hear of otherwise.
    if (s.trouble != m_status.trouble)
    {
        auto text = [](const QString &why)
        {
            return tr("%1. The clip is kept in memory until that works.").arg(why);
        };
        if (!s.trouble.isEmpty())
            say(text(s.trouble));
        else if (s.running && m_message->text() == text(m_status.trouble))
            say(tr("The clip could be written after all."));
        m_known = false; // the tray says it too
    }
    if (s.other != m_status.other)
    {
        auto text = [](const QString &name)
        {
            return tr("Another program is recording or streaming, too: %1. Your graphics card has one part for video, which both share, "
                      "so games and clips may stutter. If you do not need both, close one.")
                .arg(name);
        };
        if (!s.other.isEmpty() && s.trouble.isEmpty())
            say(text(s.other));
        else if (s.other.isEmpty() && m_message->text() == text(m_status.other))
            say(QString());
    }
    if (s.left == 1)
        m_old->setText(tr("Finishing a clip you saved: %1%").arg(s.percent));
    else if (s.left)
        m_old->setText(tr("Finishing %1 clips you saved: %2%").arg(s.left).arg(s.percent));
    else if (s.finished)
        m_old->setText(s.failed ? tr("%1 of the clips you saved could not be finished. Trophy tries again the next time it is opened.").arg(s.failed)
                                : tr("The clips you saved are done."));
    if (s.left || s.finished)
        m_old->show();
    bool same = m_known && s.running == was && s.recording == m_status.recording;
    m_status = s;
    m_known = true;
#ifdef Q_OS_WIN
    if (m_updater)
        m_updater->setPlaying(s.playing);
    showUpdate();
#endif
    fit();

    QString state = s.recording ? tr("Recording %1×%2 (%3)").arg(s.width).arg(s.height).arg(s.encoder)
#ifndef Q_OS_WIN // which does not ask
                  : s.running ? tr("Waiting for you to choose a screen")
#endif
                  : m_retry.isActive()     ? tr("Starting again")
                  : m_started || s.running ? tr("Starting")
                                           : tr("Not recording");
    m_state->setText(state);
    m_buffer->setRange(0, qMax(1, s.seconds * 10));
    m_buffer->setValue(int(s.buffered * 10));
    QString amount = tr("Nothing in memory");
    if (s.recording)
    {
        amount = tr("%1 of %2 seconds in memory, %3 MB").arg(int(s.buffered)).arg(s.seconds).arg(qRound(s.megabytes));
        if (!s.shortcut.isEmpty())
            amount += tr(". Press %1 to save a clip.").arg(s.shortcut);
    }
    m_amount->setText(amount);
    m_save->setEnabled(s.recording);
    m_traySave->setEnabled(s.recording);
    QString toggle = s.running || m_started || m_retry.isActive() ? tr("Stop recording") : tr("Start recording");
    m_toggle->setText(toggle);
    m_trayToggle->setText(toggle);
    m_toggle->setEnabled(s.running || !m_started);
    m_trayToggle->setEnabled(m_toggle->isEnabled());
    if (!same)
    {
        QIcon icon = dot(s.recording, !m_notice.isEmpty() || !s.trouble.isEmpty());
        m_tray.setIcon(icon);
        setWindowIcon(icon);
        m_tray.setToolTip("Trophy: " + (!s.trouble.isEmpty()  ? tr("a clip cannot be written")
                                        : !m_notice.isEmpty() ? m_notice
                                                              : state));
    }
}

// The recorder ended and we did not ask it to.
void Window::recorderGone()
{
    static const int delays[] = { 1, 2, 5, 10, 20, 30, 60, 60, 60, 60 }; // in seconds
    QString why = lastError();
    QFile log(recorderLogPath());
    if (log.open(QIODevice::ReadOnly) && ("\n" + log.readAll().replace("\r", "")).contains("\nstopped\n"))
    {
        say(tr("Recording was stopped.")); // from a terminal, or while logging out
        return;
    }
    // Whoever ends it wants it to be gone: it stays off until somebody starts it, or logs in again. Before it recorded, it may also
    // have given up by itself, and said why.
    if ((m_seen || why.isEmpty()) && cb_ended_by_force(m_watch))
    {
        LOGN("somebody ended the recorder by force, so it stays off");
        QString time = QLocale().toString(QTime::currentTime(), QLocale::ShortFormat);
        QString text = tr("Another program, such as the task manager, ended the recording at %1, so it stays off. "
                          "Clips you saved before are finished.")
                           .arg(time);
        m_gone.clear();
        m_tries = 0;
        say(text);
        notify(text);
        finishOld();
        return;
    }
    LOGW("the recorder is gone%s%s", why.isEmpty() ? "" : ": ", why.toUtf8().constData());
    if (m_seen)
    { // the first time, not when starting it again did not help
        QString time = QLocale().toString(QTime::currentTime(), QLocale::ShortFormat);
        m_gone = why.isEmpty() ? tr("The recorder stopped unexpectedly at %1.").arg(time)
                               : tr("The recorder stopped at %1: %2.").arg(time, why);
    }
    // What never worked will not work now, and nobody wants to be asked for a screen
    // again after closing that question.
    bool again = !m_gone.isEmpty() && !why.contains("was cancelled");
    if (again && m_tries < int(std::size(delays)))
    {
        say(tr("%1 Starting it again…").arg(m_gone));
        m_retry.start(delays[m_tries++] * 1000);
        m_known = false;
        return;
    }
    if (m_gone.isEmpty())
    {
        say(why.isEmpty() ? tr("The recorder stopped unexpectedly.") : why);
        return;
    }
    QString text = tr("%1 It could not be started again%2.").arg(m_gone, why.isEmpty() ? QString() : ": " + why);
    m_gone.clear();
    m_tries = 0;
    say(text);
    notify(text);
}

// Shown by the tray icon alone, as nothing may cover the screen.
void Window::notify(const QString &text)
{
    m_notice = isActiveWindow() ? QString() : text;
    m_known = false;
}

void Window::startOrStop()
{
    m_tries = 0;
    m_gone.clear();
    if (m_retry.isActive())
    {
        m_retry.stop();
        say(QString());
        onStatus(m_status);
    }
    else if (m_status.running)
    {
        LOGN("told to stop recording");
        m_started = false;
        emit requestStop();
    }
    else if (!m_started && launch())
    {
        say(QString());
    }
}

// Clips that were not done when Trophy, or the computer, ended the last time. A recorder sees to
// them too, but it may be long until somebody starts one. Goes on without this window.
void Window::finishOld()
{
    QProcess p;
    p.setProgram(recorderProgram());
    p.setArguments({ "finish" });
    p.setStandardInputFile(QProcess::nullDevice());
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.startDetached();
}

bool Window::launch()
{
    QString log = recorderLogPath();
    QDir().mkpath(QFileInfo(log).path());
    // The one before, in case it says why that ended
    QString before = QFileInfo(log).path() + "/recorder-before.log";
    QFile::remove(before);
    QFile::rename(log, before);
    QProcess p;
    p.setProgram(recorderProgram());
    p.setArguments({ "run" });
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(log);
    // Detached, because the recorder outlives this program.
    qint64 pid = 0;
    cb_watch_close(m_watch);
    m_watch = -1;
    if (!p.startDetached(&pid))
    {
        say(tr("Cannot start %1: %2").arg(recorderProgram(), p.errorString()));
        return false;
    }
    m_watch = cb_watch(pid);
    LOGN("started a recorder%s", m_tries ? " again" : "");
    m_started = true;
    m_seen = false;
    m_since.start();
    onStatus(m_status);
    return true;
}

void Window::save()
{
    if (!m_status.recording)
        return;
    m_seconds->interpretText(); // from the tray, while something is half typed
    m_asked = m_limit->isChecked() ? m_mb->value() : -1;
    emit requestSave(m_seconds->value(), m_asked);
}

void Window::openSettings()
{
    if (auto *open = findChild<SettingsDialog *>())
    {
        open->raise();
        open->activateWindow();
        return;
    }
    auto *d = new SettingsDialog(this, m_status.recording ? m_status.encoder : QString(), m_updater,
                                 m_status.recording ? QSize(m_status.width, m_status.height) : QSize());
    d->setAttribute(Qt::WA_DeleteOnClose);
    connect(d, &SettingsDialog::poolChanged, this, &Window::requestReloadPools);
    connect(d, &QDialog::accepted, this, &Window::readDefaults);
    d->show();
}

// With the last clip, or asking for one.
void Window::openShare()
{
    if (!QProcess::startDetached(shareProgram(), QFileInfo::exists(m_clip) ? QStringList(m_clip)
                                                                           : QStringList()))
        say(tr("Cannot start %1.").arg(shareProgram()));
}

// A file, as it is far too long for a message in most chats.
void Window::report()
{
    QStringList shown{ m_state->text(), m_amount->text(), m_notice, m_message->text() };
    shown.removeAll(QString());
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation), why;
    QString path = saveReport(problemReport(shown.join("; "), m_status.all), dir.isEmpty() ? QDir::homePath() : dir, &why);
    reveal();
    if (path.isEmpty())
    {
        say(tr("The log could not be saved: %1").arg(why));
        return;
    }
    LOGN("a report was saved");
    auto *file = new QMimeData; // to be pasted into a chat
    file->setUrls({ QUrl::fromLocalFile(path) });
    QGuiApplication::clipboard()->setMimeData(file);
    showInFolder(path);
    say(tr("Your log is %1, in the folder that just opened. Nothing was sent: drag it into a chat with whoever helps you, "
           "or paste it there. It tells about your computer, your settings and what Trophy did, with the names of games "
           "and clips, but not yours.")
            .arg(QFileInfo(path).fileName()));
}

void Window::reveal()
{
    showNormal();
    raise();
    activateWindow();
}

// Never leave the screen being recorded without anyone knowing.
void Window::quit()
{
    if (m_status.running)
    {
        QMessageBox q(QMessageBox::Question, "Trophy", tr("Keep recording in the background?"),
                      QMessageBox::NoButton, isVisible() ? this : nullptr);
        q.setInformativeText(tr("`trophy-clips save` and your shortcut keep working. Stopping discards "
                                "what is in memory. Clips you saved are finished either way."));
        auto *keep = q.addButton(tr("Keep recording"), QMessageBox::AcceptRole);
        auto *stop = q.addButton(tr("Stop recording"), QMessageBox::DestructiveRole);
        q.addButton(QMessageBox::Cancel);
        q.setDefaultButton(keep);
        q.exec();
        if (q.clickedButton() == stop)
        {
            char reply[64];
            cb_ipc_request("stop", reply, sizeof reply);
        }
        else if (q.clickedButton() != keep)
        {
            return;
        }
    }
    QCoreApplication::exit(); // not quit(), which the open window would refuse
}

void Window::closeEvent(QCloseEvent *e)
{
    e->ignore();
    if (QSystemTrayIcon::isSystemTrayAvailable())
        hide();
    else
        quit();
}

// Somebody looks at the window, which says it all.
void Window::changeEvent(QEvent *e)
{
    if (e->type() == QEvent::ActivationChange && isActiveWindow() && !m_notice.isEmpty())
    {
        m_notice.clear();
        m_known = false;
    }
    QMainWindow::changeEvent(e);
}

void Window::showEvent(QShowEvent *e)
{
    m_poll.setInterval(250);
    QMainWindow::showEvent(e);
}

void Window::hideEvent(QHideEvent *e)
{
    m_poll.setInterval(1000); // only the icon needs it now
    QMainWindow::hideEvent(e);
}
