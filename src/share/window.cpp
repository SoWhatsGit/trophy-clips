// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/window.h"
#include "gui/core.h"
#include "share/timeline.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMimeData>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QShortcut>
#include <QSlider>
#include <QVBoxLayout>

#include <array>
#include <cmath>

// ---- View

View::View(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(320, 180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

QSize View::fitted() const
{
    return m_shape.scaled(size(), Qt::KeepAspectRatio);
}

void View::report()
{
    emit sized(fitted() * devicePixelRatioF());
}

void View::setShape(int width, int height)
{
    m_shape = QSize(width, height);
    m_image = QImage();
    report();
    update();
}

void View::setImage(const QImage &i)
{
    m_image = i;
    update();
}

void View::paintEvent(QPaintEvent *)
{
    QPainter g(this);
    g.fillRect(rect(), Qt::black);
    if (m_image.isNull())
        return;
    QRect r(QPoint(), fitted());
    r.moveCenter(rect().center());
    g.setRenderHint(QPainter::SmoothPixmapTransform);
    g.drawImage(r, m_image);
}

// ---- ShareWindow

static QString clock(double t)
{
    int tenths = int(std::lround(t * 10));
    return QString("%1:%2.%3").arg(tenths / 600).arg(tenths / 10 % 60, 2, 10, QChar('0')).arg(tenths % 10);
}

ShareWindow::ShareWindow()
{
    setWindowTitle(tr("Trim and share"));
    auto *box = new QVBoxLayout(this);
    m_view = new View;
    box->addWidget(m_view, 1);
    m_line = new Timeline;
    m_line->setObjectName("timeline");
    box->addWidget(m_line);

    m_play = new QPushButton(tr("Play"));
    m_play->setObjectName("play");
    m_times = new QLabel;
    m_times->setObjectName("times");
    m_other = new QPushButton(tr("Open another…"));
    m_other->setToolTip(tr("Or drag a video from your files onto this window."));
    auto *row = new QHBoxLayout;
    row->addWidget(m_play);
    row->addWidget(m_times, 1);
    row->addWidget(m_other);
    box->addLayout(row);

    m_trackGrid = new QGridLayout;
    m_trackGrid->setColumnStretch(9, 1);
    box->addLayout(m_trackGrid);

    m_share = new QPushButton(tr("Get a link"));
    m_share->setObjectName("share");
    m_share->setDefault(true);
    m_share->setToolTip(tr("Uploads this part to catbox.moe, compressed to fit into 200 MB if "
                           "need be. Anyone who has the link can watch it.\n"
                           "The link is made for Discord and goes through x266.mov, which keeps the "
                           "IP addresses of those who open it for 30 days."));
    m_save = new QPushButton(tr("Save a copy…"));
    m_save->setObjectName("saveAs");
    auto *send = new QHBoxLayout;
    send->addWidget(m_save);
    send->addStretch(1);
    send->addWidget(m_share);
    box->addLayout(send);

    m_progress = new QProgressBar;
    m_stop = new QPushButton(tr("Cancel"));
    m_stop->setObjectName("cancel");
    auto *work = new QHBoxLayout;
    work->addWidget(m_progress, 1);
    work->addWidget(m_stop);
    box->addLayout(work);
    m_message = new QLabel;
    m_message->setObjectName("message");
    m_message->setWordWrap(true);
    m_link = new QLineEdit;
    m_link->setObjectName("link");
    m_link->setReadOnly(true);
    m_copy = new QPushButton(tr("Copy for Discord"));
    m_copy->setObjectName("copyDiscord");
    m_copyPlain = new QPushButton(tr("Copy plain link"));
    m_copyPlain->setObjectName("copyPlain");
    m_copyPlain->setToolTip(tr("For everywhere else: opens the video itself, straight from the host."));
    auto *result = new QHBoxLayout;
    result->addWidget(m_message, 1);
    result->addWidget(m_link, 1);
    result->addWidget(m_copy);
    result->addWidget(m_copyPlain);
    box->addLayout(result);
    say(QString());
    resize(900, 700);

    connect(m_play, &QPushButton::clicked, this, &ShareWindow::playOrPause);
    connect(m_view, &View::clicked, this, &ShareWindow::playOrPause);
    connect(m_other, &QPushButton::clicked, this, &ShareWindow::choose);
    connect(m_line, &Timeline::partChanged, this, &ShareWindow::updateTimes);
    connect(m_line, &Timeline::sought, this, [this](double t)
    {
        if (m_player)
            m_player->seek(t);
    });
    connect(m_share, &QPushButton::clicked, this, [this]
    {
        share(false);
    });
    connect(m_save, &QPushButton::clicked, this, &ShareWindow::saveAs);
    connect(m_stop, &QPushButton::clicked, this, [this]
    {
        m_cancel = true;
        m_upload.cancel();
        if (!m_cutter.joinable()) // otherwise it says when it has stopped
            setBusy(false);
    });
    connect(m_copy, &QPushButton::clicked, this, [this]
    {
        take(false);
    });
    connect(m_copyPlain, &QPushButton::clicked, this, [this]
    {
        take(true);
    });
    connect(this, &ShareWindow::cutProgress, m_progress, &QProgressBar::setValue,
            Qt::QueuedConnection);
    connect(this, &ShareWindow::cutDone, this, [this](const QString &path, const QString &error)
    {
        m_cutter.join();
        if (path.isEmpty())
        {
            LOGW("a clip could not be cut or copied: %s", error.toUtf8().constData());
            setBusy(false);
            say(error);
        }
        else if (m_sharing)
        {
            this->send(m_copies.finish(path, m_now.key()));
        }
        else
        {
            setBusy(false);
            say(tr("Saved %1 (%2 MB)").arg(QFileInfo(path).fileName()).arg(QFileInfo(path).size() / 1e6, 0, 'f', 1));
        }
    }, Qt::QueuedConnection);
    connect(&m_upload, &Upload::progress, this, [this](int percent)
    {
        m_progress->setValue(percent);
        if (percent == 100)
            m_progress->setFormat(tr("Waiting for the link"));
    });
    connect(&m_upload, &Upload::failed, this, [this](const QString &why)
    {
        LOGW("sending a clip failed: %s", why.toUtf8().constData());
        setBusy(false);
        say(tr("%1 You can try again.").arg(why));
    });
    connect(&m_upload, &Upload::done, this, [this](const QString &link)
    {
        setBusy(false);
        m_now.link = link;
        m_history.remember(m_now);
        copy(m_wantPlain ? link : forDiscord(link));
        showLink(m_now, m_wantPlain ? tr("The link is on your clipboard.") : tr("The link for Discord is on your clipboard."));
        m_works = true;
        updateButton();
    });
    connect(&m_upload, &Upload::checked, this, [this](bool gone)
    {
        const Shared *old = m_history.find(m_now);
        if (gone || !old)
        {
            upload();
            return;
        }
        setBusy(false);
        copy(m_wantPlain ? old->link : forDiscord(old->link));
        showLink(*old, m_wantPlain ? tr("Already shared, so the same link is on your clipboard.")
                                   : tr("Already shared, so the same link for Discord is on your clipboard."));
        m_works = true;
    });

    auto key = [this](QKeySequence k, auto what)
    {
        connect(new QShortcut(k, this), &QShortcut::activated, this, what);
    };
    key(Qt::Key_Space, [this]
    {
        playOrPause();
    });
    key(Qt::Key_Left, [this]
    {
        step(-1);
    });
    key(Qt::Key_Right, [this]
    {
        step(1);
    });
    key(Qt::SHIFT | Qt::Key_Left, [this]
    {
        step(-60);
    });
    key(Qt::SHIFT | Qt::Key_Right, [this]
    {
        step(60);
    });
    key(Qt::Key_I, [this]
    {
        if (m_player)
            m_line->setPart(m_player->position(), m_line->end());
    });
    key(Qt::Key_O, [this]
    {
        if (m_player)
            m_line->setPart(m_line->start(), m_player->position());
    });
    m_line->setToolTip(tr("Drag the ends to trim, or press I and O at the right moments. "
                          "Space plays, the arrow keys go frame by frame."));
    // The keys above are for the clip, so buttons do not take the keyboard.
    for (QPushButton *b : { m_play, m_other, m_save, m_share, m_stop, m_copy, m_copyPlain })
        b->setFocusPolicy(Qt::NoFocus);
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    setBusy(false);
}

ShareWindow::~ShareWindow()
{
    m_cancel = true;
    if (m_cutter.joinable())
        m_cutter.join();
}

void ShareWindow::choose()
{
    cb_config c;
    char err[768];
    cb_config_defaults(&c);
    cb_config_load(&c, configPath().toUtf8(), 1, err, sizeof err);
    QString path = QFileDialog::getOpenFileName(this, tr("Choose a clip"),
                                                m_file.isEmpty() ? QString::fromUtf8(c.dir) : QFileInfo(m_file).path(),
                                                tr("Videos (*.mp4 *.mkv *.mov *.webm)"));
    if (!path.isEmpty())
        open(path);
}

// The one video that is being dragged, or empty.
static QString dragged(const QMimeData *m)
{
    static const QStringList kinds{ "mp4", "mkv", "mov", "webm" };
    const QList<QUrl> all = m->urls();
    QString path = all.size() == 1 ? all[0].toLocalFile() : QString();
    return kinds.contains(QFileInfo(path).suffix().toLower()) ? path : QString();
}

void ShareWindow::dragEnterEvent(QDragEnterEvent *e)
{
    if (!m_busy && !dragged(e->mimeData()).isEmpty())
        e->acceptProposedAction();
}

void ShareWindow::dropEvent(QDropEvent *e)
{
    QString path = dragged(e->mimeData());
    if (m_busy || path.isEmpty())
        return;
    e->setDropAction(Qt::CopyAction); // or a file manager may take it for moved
    e->accept();
    // Not in here: the file manager waits until this returns.
    QMetaObject::invokeMethod(this, [this, path]
    {
        if (!m_busy && open(path))
            activateWindow();
    }, Qt::QueuedConnection);
}

bool ShareWindow::open(const QString &path)
{
    auto p = std::make_unique<Player>();
    if (m_silent)
        p->silence();
    connect(p.get(), &Player::picture, m_view, &View::setImage);
    connect(p.get(), &Player::moved, m_line, &Timeline::setPosition);
    connect(p.get(), &Player::stopped, this, [this]
    {
        m_play->setText(tr("Play"));
    });
    connect(p.get(), &Player::soundFailed, this, &ShareWindow::say);
    connect(m_view, &View::sized, p.get(), &Player::setSize);
    QString why;
    if (!p->open(path, &why))
    {
        LOGW("a video could not be opened: %s", why.toUtf8().constData());
        say(tr("%1: %2").arg(QFileInfo(path).fileName(), why));
        return false;
    }
    m_player = std::move(p);
    m_file = path;
    m_bytes = QFileInfo(path).size();
    m_print = History::fingerprint(path);
    m_history.load();
    say(QString());
    setWindowTitle(tr("Trim and share: %1").arg(QFileInfo(path).fileName()));

    const cb_clip_info &i = m_player->info();
    while (QLayoutItem *item = m_trackGrid->takeAt(0))
    {
        delete item->widget();
        delete item;
    }
    m_tracks.clear();
    m_volumes.clear();
    if (!i.n_tracks)
        m_trackGrid->addWidget(new QLabel(tr("This clip has no sound.")), 0, 0);
    for (int k = 0; k < i.n_tracks; k++)
    {
        auto *b = new QCheckBox(QString::fromUtf8(i.track[k]));
        b->setObjectName(QString("track%1").arg(k));
        b->setFocusPolicy(Qt::NoFocus);
        b->setChecked(k == 0); // the mix, or whatever players would play
        connect(b, &QCheckBox::clicked, this, [this, k]
        {
            trackClicked(k);
        });
        auto *v = new QSlider(Qt::Horizontal);
        v->setObjectName(QString("volume%1").arg(k));
        v->setFocusPolicy(Qt::NoFocus);
        v->setRange(0, 200);
        v->setPageStep(10);
        v->setValue(100);
        v->setMinimumWidth(90);
        v->setToolTip(tr("How loud this track is in the copy. 100% is as recorded."));
        auto *percent = new QLabel;
        percent->setMinimumWidth(percent->fontMetrics().horizontalAdvance("200% "));
        connect(v, &QSlider::valueChanged, this, [this, k, v](int now)
        {
            if (now != 100 && std::abs(now - 100) < 4)
            { // easy to find again
                v->setValue(100);
                return;
            }
            showVolume(k);
            m_player->setVolume(k, now);
            partChanged();
        });
        m_tracks << b;
        m_volumes << v;
        const int row = k / 3, column = k % 3 * 3;
        m_trackGrid->addWidget(b, row, column);
        m_trackGrid->addWidget(v, row, column + 1);
        m_trackGrid->addWidget(percent, row, column + 2);
        showVolume(k);
    }
    m_player->setTracks(tracks());
    m_view->setShape(i.width, i.height);
    m_line->setLength(i.seconds);
    m_play->setText(tr("Play"));
    setBusy(false);

    // Go on where this clip was left the last time.
    const Shared *last = m_history.latest(m_print);
    if (last && last->end <= std::lround(i.seconds * 1000) + 1)
    {
        for (int k = 0; k < m_tracks.size(); k++)
            m_tracks[k]->setChecked(last->tracks >> k & 1);
        for (int k = 0; k < m_tracks.size(); k++)
        {
            m_volumes[k]->setValue(last->volume.value(k, 100));
            showVolume(k);
        }
        m_player->setTracks(tracks());
        m_line->setPart(last->start / 1000., last->end / 1000.);
        m_player->seek(m_line->start());
        if (last->online())
        {
            showLink(*last, tr("You shared this part."));
        }
        else
        {
            say(tr("You shared this part before. Its link has expired, but you can get a new one."));
        }
    }
    updateButton();
    return true;
}

// The mix already has the others in it: together, they would be heard twice.
void ShareWindow::trackClicked(int i)
{
    bool mix = m_tracks.size() > 1 && m_tracks[0]->text() == "mix";
    if (mix && m_tracks[i]->isChecked())
        for (int k = 0; k < m_tracks.size(); k++)
            if ((i == 0) != (k == 0))
                m_tracks[k]->setChecked(false);
    for (int k = 0; k < m_tracks.size(); k++)
        showVolume(k);
    m_player->setTracks(tracks());
    partChanged();
}

void ShareWindow::showVolume(int i)
{
    m_volumes[i]->setEnabled(m_tracks[i]->isChecked());
    auto *percent = qobject_cast<QLabel *>(
        m_trackGrid->itemAtPosition(i / 3, i % 3 * 3 + 2)->widget());
    percent->setEnabled(m_tracks[i]->isChecked());
    percent->setText(tr("%1%").arg(m_volumes[i]->value()));
}

unsigned ShareWindow::tracks() const
{
    unsigned bits = 0;
    for (int k = 0; k < m_tracks.size(); k++)
        bits |= unsigned(m_tracks[k]->isChecked()) << k;
    return bits;
}

void ShareWindow::updateTimes()
{
    double seconds = m_line->end() - m_line->start();
    QString text = tr("%1 to %2 (%3 seconds)").arg(clock(m_line->start()), clock(m_line->end())).arg(seconds, 0, 'f', 1);
    if (m_player)
    {
        const cb_clip_info &i = m_player->info();
        if (i.seconds > 0 && suffers(qint64(m_bytes * seconds / i.seconds), seconds, i.width, i.height, i.fps))
            text += tr(". Too long to look good as a link; try a shorter part.");
    }
    m_times->setText(text);
    partChanged();
}

void ShareWindow::playOrPause()
{
    if (!m_player)
        return;
    if (m_player->playing())
    {
        m_player->pause();
        m_play->setText(tr("Play"));
        return;
    }
    double at = m_player->position();
    if (at < m_line->start() || at > m_line->end() - .05)
        at = m_line->start();
    m_player->play(at, m_line->end());
    m_play->setText(tr("Pause"));
}

void ShareWindow::step(int frames)
{
    if (!m_player)
        return;
    double fps = m_player->info().fps;
    double at = (std::round(m_player->position() * fps) + frames) / fps;
    m_player->seek(qBound(0., at, m_player->info().seconds));
    m_play->setText(tr("Play"));
}

void ShareWindow::say(const QString &text)
{
    m_message->setText(text);
    m_link->hide();
    m_copy->hide();
    m_copyPlain->hide();
}

void ShareWindow::setBusy(bool busy, const QString &what)
{
    m_busy = busy;
    m_progress->setVisible(busy);
    m_progress->setFormat(what + " %p%");
    m_progress->setValue(0);
    m_stop->setVisible(busy);
    m_share->setEnabled(!busy && m_player);
    m_save->setEnabled(!busy && m_player);
    m_other->setEnabled(!busy);
}

void ShareWindow::cut(const Shared &part, const QString &to, qint64 maxBytes)
{
    say(QString());
    setBusy(true, tr("Preparing,"));
    m_cancel = false;
    if (m_player->playing())
        playOrPause(); // leave the computer to the work
    QByteArray from = m_file.toUtf8(), dest = to.toUtf8();
    double start = part.start / 1000., end = part.end / 1000.;
    unsigned bits = part.tracks;
    std::array<int, CB_CLIP_TRACKS> volume;
    for (int k = 0; k < CB_CLIP_TRACKS; k++)
        volume[k] = part.volume.value(k, 100);
    m_cutter = std::thread([=]
    {
        char err[768] = "";
        cb_clip_cut c = {};
        c.from = from;
        c.to = dest;
        c.start = start;
        c.end = end;
        c.tracks = bits;
        c.volume = volume.data();
        c.max_bytes = maxBytes;
        c.ud = this;
        c.progress = [](void *ud, int percent) -> int
        {
            auto *w = static_cast<ShareWindow *>(ud);
            emit w->cutProgress(percent);
            return w->m_cancel;
        };
        int r = cb_clip_export(&c, err, sizeof err);
        emit cutDone(r ? QString() : to, QString::fromUtf8(err));
    });
}

Shared ShareWindow::selection() const
{
    Shared s;
    s.clip = m_print;
    s.name = QFileInfo(m_file).fileName();
    s.start = std::lround(m_line->start() * 1000);
    s.end = std::lround(m_line->end() * 1000);
    s.tracks = tracks();
    bool changed = false;
    for (int k = 0; k < m_volumes.size(); k++)
    { // only what can be heard counts
        s.volume << (s.tracks >> k & 1 ? m_volumes[k]->value() : 100);
        changed |= s.volume.last() != 100;
    }
    if (!changed)
        s.volume.clear();
    return s;
}

void ShareWindow::updateButton()
{
    const Shared *s = m_history.find(selection());
    m_share->setText(s && s->online() ? tr("Copy the link") : tr("Get a link"));
}

void ShareWindow::partChanged()
{
    updateButton();
    if (!m_player || m_busy)
        return;
    const Shared now = selection();
    if (!m_link->isHidden() && !m_shown.samePart(now))
        say(QString()); // or somebody takes the link of another part for this one's
    const Shared *s = m_history.find(now);
    if (s && s->online() && m_link->isHidden())
        showLink(*s, tr("You shared this part."));
}

// The host may have lost what a link from before leads to, so look first.
void ShareWindow::take(bool plain)
{
    if (m_works)
        copy(plain ? m_plain : m_link->text());
    else
        share(plain);
}

void ShareWindow::showLink(const Shared &s, const QString &text)
{
    m_shown = s;
    m_works = false;
    say(s.expires ? tr("%1 It works until %2.").arg(text, QLocale().toString(QDateTime::fromSecsSinceEpoch(s.expires), QLocale::ShortFormat))
                  : text);
    m_plain = s.link;
    m_link->setText(forDiscord(s.link));
    m_link->setCursorPosition(0);
    m_link->show();
    m_copy->show();
    m_copyPlain->show();
}

QString ShareWindow::forDiscord(const QString &link) const
{
    const cb_clip_info &i = m_player->info();
    return discordLink(link, i.width, i.height);
}

void ShareWindow::copy(const QString &link)
{
    QApplication::clipboard()->setText(link);
    // Wayland lets only the window in use do that. If the user is elsewhere by
    // now, do it again when they come back.
    m_uncopied = !isActiveWindow() && QGuiApplication::platformName().startsWith("wayland")
                   ? link
                   : QString();
}

void ShareWindow::changeEvent(QEvent *e)
{
    if (e->type() == QEvent::ActivationChange && isActiveWindow() && !m_uncopied.isEmpty())
        copy(m_uncopied);
    QWidget::changeEvent(e);
}

void ShareWindow::share(bool plain)
{
    if (m_busy || !m_player)
        return;
    m_wantPlain = plain;
    m_now = selection();
    m_sharing = true;
    m_cancel = false;
    const Shared *old = m_history.find(m_now);
    if (!old || !old->online())
    {
        upload();
        return;
    }
    // Hosts may remove files early, so look first.
    say(QString());
    setBusy(true, tr("Checking the link,"));
    m_upload.check(old->link);
}

void ShareWindow::upload()
{
    // It may still be there: sending it failed, or its link is gone.
    if (const QString old = Copies::file(m_now.key()); QFile::exists(old))
    {
        send(old);
        return;
    }
    cut(m_now, m_copies.draft(m_now.key()), kLargestUpload);
}

void ShareWindow::saveAs()
{
    if (m_busy || !m_player)
        return;
    QFileInfo f(m_file);
    QString to = QFileDialog::getSaveFileName(this, tr("Save a copy"),
                                              f.path() + '/' + f.completeBaseName() + tr("_cut") + ".mp4", tr("Video (*.mp4)"));
    if (to.isEmpty())
        return;
    if (QFileInfo(to) == f)
    {
        say(tr("Choose another name: the copy cannot replace the clip it is made from."));
        return;
    }
    m_sharing = false;
    cut(selection(), to, 0);
}

void ShareWindow::send(const QString &file)
{
    if (m_cancel)
    {
        setBusy(false);
        return;
    }
    say(QString());
    setBusy(true, tr("Uploading to Catbox,"));
    m_now.host = "Catbox";
    m_now.sent = QDateTime::currentSecsSinceEpoch();
    m_now.expires = 0;
    m_upload.start(file);
}

void ShareWindow::closeEvent(QCloseEvent *e)
{
    m_cancel = true;
    m_upload.cancel();
    e->accept();
}
