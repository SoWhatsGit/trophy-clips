// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/window.h"
#include "gui/core.h"
#include "share/timeline.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QStandardPaths>
#include <QVBoxLayout>

#include <cmath>

// ---- View

View::View(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(320, 180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

QSize View::fitted() const { return m_shape.scaled(size(), Qt::KeepAspectRatio); }

void View::report() { emit sized(fitted() * devicePixelRatioF()); }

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

static QSettings settings()
{
    return QSettings(QFileInfo(configPath()).path() + "/share.ini", QSettings::IniFormat);
}

static QString cacheTemplate()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(dir);
    return dir + "/share-XXXXXX"; // on disk: copies can be large, and /tmp is often memory
}

static QString clock(double t)
{
    int tenths = int(std::lround(t * 10));
    return QString("%1:%2.%3").arg(tenths / 600).arg(tenths / 10 % 60, 2, 10, QChar('0'))
        .arg(tenths % 10);
}

ShareWindow::ShareWindow() : m_dir(cacheTemplate())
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
    auto *other = new QPushButton(tr("Open another…"));
    auto *row = new QHBoxLayout;
    row->addWidget(m_play);
    row->addWidget(m_times, 1);
    row->addWidget(other);
    box->addLayout(row);

    m_trackRow = new QHBoxLayout;
    box->addLayout(m_trackRow);

    m_host = new QComboBox;
    m_host->setObjectName("host");
    for (const Host &h : hosts())
        m_host->addItem(tr("%1, kept %2, up to %3 MB").arg(h.name, tr(h.kept))
                            .arg(h.maxBytes / 1000000), QString(h.id));
    m_host->setCurrentIndex(qMax(0, m_host->findData(settings().value("host").toString())));
    m_host->setToolTip(tr("A public service: anyone who has the link can watch the clip."));
    m_share = new QPushButton(tr("Get a link"));
    m_share->setObjectName("share");
    m_share->setDefault(true);
    m_save = new QPushButton(tr("Save a copy…"));
    m_save->setObjectName("saveAs");
    auto *send = new QHBoxLayout;
    send->addWidget(m_save);
    send->addStretch(1);
    send->addWidget(new QLabel(tr("Upload to")));
    send->addWidget(m_host);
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
    m_copy = new QPushButton(tr("Copy"));
    auto *result = new QHBoxLayout;
    result->addWidget(m_message, 1);
    result->addWidget(m_link, 1);
    result->addWidget(m_copy);
    box->addLayout(result);
    say(QString());
    resize(900, 700);

    connect(m_play, &QPushButton::clicked, this, &ShareWindow::playOrPause);
    connect(m_view, &View::clicked, this, &ShareWindow::playOrPause);
    connect(other, &QPushButton::clicked, this, &ShareWindow::choose);
    connect(m_line, &Timeline::partChanged, this, &ShareWindow::updateTimes);
    connect(m_line, &Timeline::sought, this, [this](double t) {
        if (m_player)
            m_player->seek(t);
    });
    connect(m_host, &QComboBox::activated, this, [this] {
        settings().setValue("host", m_host->currentData());
    });
    connect(m_share, &QPushButton::clicked, this, &ShareWindow::share);
    connect(m_save, &QPushButton::clicked, this, &ShareWindow::saveAs);
    connect(m_stop, &QPushButton::clicked, this, [this] {
        m_cancel = true;
        m_upload.cancel();
        if (!m_cutter.joinable()) // otherwise it says when it has stopped
            setBusy(false);
    });
    connect(m_copy, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(m_link->text());
    });
    connect(this, &ShareWindow::cutProgress, m_progress, &QProgressBar::setValue,
            Qt::QueuedConnection);
    connect(this, &ShareWindow::cutDone, this, [this](const QString &path, const QString &error) {
        m_cutter.join();
        if (path.isEmpty()) {
            setBusy(false);
            say(error);
        } else if (m_sharing) {
            m_ready = path;
            m_readyKey = m_key;
            this->send(path);
        } else {
            setBusy(false);
            say(tr("Saved %1 (%2 MB)").arg(QFileInfo(path).fileName())
                    .arg(QFileInfo(path).size() / 1e6, 0, 'f', 1));
        }
    }, Qt::QueuedConnection);
    connect(&m_upload, &Upload::progress, this, [this](int percent) {
        m_progress->setValue(percent);
        if (percent == 100)
            m_progress->setFormat(tr("Waiting for the link"));
    });
    connect(&m_upload, &Upload::failed, this, [this](const QString &why) {
        setBusy(false);
        say(tr("%1 Try again, or choose another service.").arg(why));
    });
    connect(&m_upload, &Upload::done, this, [this](const QString &link) {
        setBusy(false);
        QApplication::clipboard()->setText(link);
        say(tr("The link is on your clipboard:"));
        m_link->setText(link);
        m_link->show();
        m_copy->show();
    });

    auto key = [this](QKeySequence k, auto what) {
        connect(new QShortcut(k, this), &QShortcut::activated, this, what);
    };
    key(Qt::Key_Space, [this] { playOrPause(); });
    key(Qt::Key_Left, [this] { step(-1); });
    key(Qt::Key_Right, [this] { step(1); });
    key(Qt::SHIFT | Qt::Key_Left, [this] { step(-60); });
    key(Qt::SHIFT | Qt::Key_Right, [this] { step(60); });
    key(Qt::Key_I, [this] {
        if (m_player)
            m_line->setPart(m_player->position(), m_line->end());
    });
    key(Qt::Key_O, [this] {
        if (m_player)
            m_line->setPart(m_line->start(), m_player->position());
    });
    m_line->setToolTip(tr("Drag the ends to trim, or press I and O at the right moments. "
                          "Space plays, the arrow keys go picture by picture."));
    // The keys above are for the clip, so buttons do not take the keyboard.
    for (QPushButton *b : { m_play, other, m_save, m_share, m_stop, m_copy })
        b->setFocusPolicy(Qt::NoFocus);
    m_host->setFocusPolicy(Qt::NoFocus);
    setFocusPolicy(Qt::StrongFocus);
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

bool ShareWindow::open(const QString &path)
{
    auto p = std::make_unique<Player>();
    if (m_silent)
        p->silence();
    connect(p.get(), &Player::picture, m_view, &View::setImage);
    connect(p.get(), &Player::moved, m_line, &Timeline::setPosition);
    connect(p.get(), &Player::stopped, this, [this] { m_play->setText(tr("Play")); });
    connect(p.get(), &Player::soundFailed, this, &ShareWindow::say);
    connect(m_view, &View::sized, p.get(), &Player::setSize);
    QString why;
    if (!p->open(path, &why)) {
        say(tr("%1: %2").arg(QFileInfo(path).fileName(), why));
        return false;
    }
    m_player = std::move(p);
    m_file = path;
    m_readyKey.clear();
    say(QString());
    setWindowTitle(tr("Trim and share: %1").arg(QFileInfo(path).fileName()));

    const cb_clip_info &i = m_player->info();
    while (QLayoutItem *item = m_trackRow->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    m_tracks.clear();
    m_trackRow->addWidget(new QLabel(i.n_tracks ? tr("Sound:") : tr("This clip has no sound.")));
    for (int k = 0; k < i.n_tracks; k++) {
        auto *b = new QCheckBox(QString::fromUtf8(i.track[k]));
        b->setObjectName(QString("track%1").arg(k));
        b->setFocusPolicy(Qt::NoFocus);
        b->setChecked(k == 0); // the mix, or whatever players would play
        connect(b, &QCheckBox::clicked, this, [this, k] { trackClicked(k); });
        m_tracks << b;
        m_trackRow->addWidget(b);
    }
    m_trackRow->addStretch(1);
    m_player->setTracks(tracks());
    m_view->setShape(i.width, i.height);
    m_line->setLength(i.seconds);
    m_play->setText(tr("Play"));
    setBusy(false);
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
    m_player->setTracks(tracks());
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
    m_times->setText(tr("%1 to %2 (%3 seconds)").arg(clock(m_line->start()), clock(m_line->end()))
                         .arg(m_line->end() - m_line->start(), 0, 'f', 1));
}

void ShareWindow::playOrPause()
{
    if (!m_player)
        return;
    if (m_player->playing()) {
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
}

void ShareWindow::cut(const QString &to, qint64 maxBytes)
{
    say(QString());
    setBusy(true, tr("Preparing,"));
    m_cancel = false;
    if (m_player->playing())
        playOrPause(); // leave the computer to the work
    QByteArray from = m_file.toUtf8(), dest = to.toUtf8();
    double start = m_line->start(), end = m_line->end();
    unsigned bits = tracks();
    m_cutter = std::thread([=] {
        char err[768] = "";
        cb_clip_cut c = {};
        c.from = from;
        c.to = dest;
        c.start = start;
        c.end = end;
        c.tracks = bits;
        c.max_bytes = maxBytes;
        c.ud = this;
        c.progress = [](void *ud, int percent) -> int {
            auto *w = static_cast<ShareWindow *>(ud);
            emit w->cutProgress(percent);
            return w->m_cancel;
        };
        int r = cb_clip_export(&c, err, sizeof err);
        emit cutDone(r ? QString() : to, QString::fromUtf8(err));
    });
}

void ShareWindow::share()
{
    if (m_busy || !m_player)
        return;
    const Host &h = hosts()[m_host->currentIndex()];
    m_sharing = true;
    m_key = QString("%1 %2 %3 %4").arg(m_line->start(), 0, 'f', 4).arg(m_line->end(), 0, 'f', 4)
                .arg(tracks()).arg(h.maxBytes);
    if (m_key == m_readyKey && QFile::exists(m_ready))
        send(m_ready);
    else
        cut(m_dir.filePath("clip.mp4"), h.maxBytes);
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
    if (QFileInfo(to) == f) {
        say(tr("Choose another name: the copy cannot replace the clip it is made from."));
        return;
    }
    m_sharing = false;
    cut(to, 0);
}

void ShareWindow::send(const QString &file)
{
    if (m_cancel) {
        setBusy(false);
        return;
    }
    const Host &h = hosts()[m_host->currentIndex()];
    say(QString());
    setBusy(true, tr("Uploading,"));
    m_upload.start(h, file);
}

void ShareWindow::closeEvent(QCloseEvent *e)
{
    m_cancel = true;
    m_upload.cancel();
    e->accept();
}
