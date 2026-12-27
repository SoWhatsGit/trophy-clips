// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

// ---- PoolEditor

PoolEditor::PoolEditor(const QString &pool, QWidget *parent) : QWidget(parent), m_name(pool)
{
    m_list = new QListWidget;
    m_list->setObjectName("poolList");
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setFixedHeight(130);
    m_hint = new QLabel(tr("Empty for now, so this track gets every application that no other "
                           "track has."));
    m_hint->setWordWrap(true);
    m_new = new QComboBox;
    m_new->setObjectName("poolNew");
    m_new->setEditable(true);
    m_new->setInsertPolicy(QComboBox::NoInsert);
    m_new->lineEdit()->setPlaceholderText(tr("Pick a running application or type a name"));
    auto *add = new QPushButton(tr("Add"));
    add->setObjectName("poolAdd");
    add->setAutoDefault(false);
    m_remove = new QPushButton(tr("Remove"));
    m_remove->setObjectName("poolRemove");
    m_remove->setAutoDefault(false);

    auto *row = new QHBoxLayout;
    row->addWidget(m_new, 1);
    row->addWidget(add);
    row->addWidget(m_remove);
    auto *box = new QVBoxLayout(this);
    box->setContentsMargins(0, 0, 0, 0);
    box->addWidget(m_list);
    box->addWidget(m_hint);
    box->addLayout(row);

    connect(add, &QPushButton::clicked, this, [this] { edit(m_new->currentText(), true); });
    connect(m_remove, &QPushButton::clicked, this, [this] {
        if (auto *item = m_list->currentItem())
            edit(item->text(), false);
    });
    connect(m_list, &QListWidget::currentRowChanged, this,
            [this](int r) { m_remove->setEnabled(r >= 0); });

    // The command line tool knows what is playing, even while not recording.
    connect(&m_apps, &QProcess::finished, this, [this] {
        QStringList apps;
        for (const QByteArray &line : m_apps.readAllStandardOutput().split('\n')) {
            QString app = QString::fromUtf8(line.split('\t').first());
            if (!app.isEmpty() && !apps.contains(app) && !cb_pool_has(&m_pool, app.toUtf8()))
                apps << app;
        }
        QStringList shown;
        for (int i = 0; i < m_new->count(); i++)
            shown << m_new->itemText(i);
        if (apps == shown || m_new->view()->isVisible())
            return;
        QString typed = m_new->currentText(); // refilling must not eat it
        m_new->clear();
        m_new->addItems(apps);
        m_new->setCurrentIndex(-1);
        m_new->setEditText(typed);
    });
    connect(&m_timer, &QTimer::timeout, this, &PoolEditor::refreshApps);
    m_timer.start(2000);
    reload();
    refreshApps();
}

PoolEditor::~PoolEditor()
{
    m_apps.disconnect(this);
    m_apps.kill();
    m_apps.waitForFinished(500);
    cb_pool_free(&m_pool);
}

void PoolEditor::refreshApps()
{
    if (m_apps.state() == QProcess::NotRunning)
        m_apps.start(recorderProgram(), { "apps", "--plain" });
}

void PoolEditor::reload()
{
    char err[768] = "";
    if (cb_pool_load(&m_pool, m_name.toUtf8(), err, sizeof err))
        m_hint->setText(QString::fromUtf8(err));
    m_list->clear();
    for (int i = 0; i < m_pool.n; i++)
        m_list->addItem(QString::fromUtf8(m_pool.apps[i]));
    m_hint->setVisible(*err || (!m_pool.n && m_name == CB_GAME_POOL));
    m_remove->setEnabled(false);
}

void PoolEditor::edit(const QString &app, bool add)
{
    char err[768] = "";
    if (app.trimmed().isEmpty())
        return;
    // Start from the file, which the command line may have changed meanwhile.
    int r = cb_pool_load(&m_pool, m_name.toUtf8(), err, sizeof err);
    if (!r)
        r = add ? cb_pool_add(&m_pool, app.toUtf8(), err, sizeof err)
                : cb_pool_remove(&m_pool, app.toUtf8());
    if (r > 0 && cb_pool_save(&m_pool, err, sizeof err))
        r = -1;
    reload();
    if (r < 0) {
        m_hint->setText(QString::fromUtf8(err));
        m_hint->show();
        return;
    }
    if (add) {
        m_new->removeItem(m_new->findText(app));
        m_new->setCurrentIndex(-1);
        m_new->clearEditText();
    }
    if (r > 0)
        emit changed();
}

// ---- TrackRow

static const struct { cb_source source; const char *label; } kSources[] = {
    { CB_SRC_APP, QT_TRANSLATE_NOOP("TrackRow", "Applications") },
    { CB_SRC_POOL, QT_TRANSLATE_NOOP("TrackRow", "Pool") },
    { CB_SRC_REST, QT_TRANSLATE_NOOP("TrackRow", "Everything else") },
    { CB_SRC_DESKTOP, QT_TRANSLATE_NOOP("TrackRow", "Everything") },
};

TrackRow::TrackRow(const cb_track_cfg &t, QWidget *parent) : QWidget(parent)
{
    m_number = new QLabel;
    m_name = new QLineEdit(QString::fromUtf8(t.name));
    m_name->setObjectName("trackName");
    m_name->setPlaceholderText(tr("Name"));
    m_name->setMaximumWidth(130);
    m_source = new QComboBox;
    m_source->setObjectName("trackSource");
    for (const auto &s : kSources)
        m_source->addItem(tr(s.label), int(s.source));
    m_source->setCurrentIndex(m_source->findData(int(t.source)));
    m_match = new QLineEdit(QString::fromUtf8(t.match));
    m_match->setObjectName("trackMatch");
    m_edit = new QPushButton(tr("Edit…"));
    m_edit->setAutoDefault(false);
    auto *del = new QPushButton(tr("Remove"));
    del->setObjectName("trackRemove");
    del->setAutoDefault(false);

    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(m_number);
    row->addWidget(m_name);
    row->addWidget(m_source);
    row->addWidget(m_match, 1);
    row->addWidget(m_edit);
    row->addWidget(del);

    connect(m_source, &QComboBox::activated, this, [this] {
        m_match->clear();
        sourceChanged();
    });
    connect(m_match, &QLineEdit::textChanged, this, &TrackRow::sourceChanged);
    connect(del, &QPushButton::clicked, this, [this] { emit removed(this); });
    connect(m_edit, &QPushButton::clicked, this, [this] {
        QDialog d(this);
        d.setWindowTitle(tr("Pool %1").arg(m_match->text().trimmed()));
        auto *box = new QVBoxLayout(&d);
        auto *pool = new PoolEditor(m_match->text().trimmed());
        connect(pool, &PoolEditor::changed, this, &TrackRow::poolChanged);
        auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(close, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        box->addWidget(pool);
        box->addWidget(close);
        d.resize(420, 300);
        d.exec();
    });
    sourceChanged();
}

void TrackRow::sourceChanged()
{
    int s = m_source->currentData().toInt();
    m_match->setVisible(s == CB_SRC_APP || s == CB_SRC_POOL);
    m_match->setPlaceholderText(s == CB_SRC_POOL ? tr("Pool name") : tr("discord, mumble"));
    m_match->setToolTip(s == CB_SRC_POOL
                            ? tr("Letters, digits, - and _")
                            : tr("Part of the application's name; commas between several"));
    m_edit->setVisible(s == CB_SRC_POOL);
    m_edit->setEnabled(cb_pool_name_ok(m_match->text().trimmed().toUtf8()));
}

void TrackRow::setNumber(int n) { m_number->setText(tr("Track %1").arg(n)); }

cb_track_cfg TrackRow::value() const
{
    cb_track_cfg t = {};
    setText(t.name, m_name->text());
    t.source = cb_source(m_source->currentData().toInt());
    if (t.source == CB_SRC_APP || t.source == CB_SRC_POOL)
        setText(t.match, m_match->text());
    return t;
}

// ---- SettingsDialog

static QComboBox *choice(const char *name, const QList<QPair<QString, QString>> &items,
                         const char *current)
{
    auto *c = new QComboBox;
    c->setObjectName(name);
    for (const auto &i : items)
        c->addItem(i.first, i.second);
    int at = c->findData(QString::fromUtf8(current));
    if (at < 0) { // set by hand in the file: keep it
        c->addItem(QString::fromUtf8(current), QString::fromUtf8(current));
        at = c->count() - 1;
    }
    c->setCurrentIndex(at);
    return c;
}

static QSpinBox *number(const char *name, int lo, int hi, int step, int value, const QString &suffix)
{
    auto *s = new QSpinBox;
    s->setObjectName(name);
    s->setRange(qMin(lo, value), qMax(hi, value));
    s->setSingleStep(step);
    s->setSuffix(suffix);
    s->setValue(value);
    return s;
}

SettingsDialog::SettingsDialog(QWidget *parent) : QDialog(parent)
{
    char err[768] = "";
    setWindowTitle(tr("Trophy settings"));
    cb_config_defaults(&m_cfg);
    int bad = cb_config_load(&m_cfg, configPath().toUtf8(), 1, err, sizeof err);

    auto *tabs = new QTabWidget;
    tabs->setObjectName("tabs");
    tabs->addTab(videoPage(), tr("Video"));
    tabs->addTab(audioPage(), tr("Audio tracks"));
    m_error = new QLabel(QString::fromUtf8(err));
    m_error->setObjectName("error");
    m_error->setWordWrap(true);
    m_error->setVisible(bad);
    auto *note = new QLabel(tr("Except for the pools, changes apply the next time you start "
                               "recording."));
    note->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &SettingsDialog::reject);

    auto *box = new QVBoxLayout(this);
    box->addWidget(tabs, 1);
    box->addWidget(m_error);
    box->addWidget(note);
    box->addWidget(buttons);
    resize(620, 540);
}

// Only what people choose. The resolution is the monitor's; everything else has
// a default that suits, and can be set in the config file.
QWidget *SettingsDialog::videoPage()
{
    auto *w = new QWidget;
    auto *f = new QFormLayout(w);
    m_seconds = number("seconds", 5, 3600, 5, m_cfg.seconds, tr(" seconds"));
    m_fps = number("fps", 10, 240, 5, m_cfg.fps, tr(" fps"));
    const bool instant = !strcmp(m_cfg.save_codec, "copy");
    m_how = choice("how", { { tr("Efficient"), "compress" },
                            { tr("Instant"), "copy" } }, instant ? "copy" : "compress");
    m_how->setToolTip(tr("Efficient: the processor compresses the clip again after you save. Smaller "
                         "files, but it takes a while.\n"
                         "Instant: kept as the graphics card recorded it, at a bitrate that suits "
                         "the size limit."));
    m_codec = choice("codec", { { tr("AV1 (best quality for its size)"), "av1" },
                                { tr("HEVC"), "hevc" },
                                { tr("H.264 (plays everywhere)"), "h264" } }, instant ? "av1" : m_cfg.save_codec);
    m_quality = choice("quality", { { tr("High"), "high" }, { tr("Balanced"), "balanced" },
                                    { tr("Small files"), "small" } }, m_cfg.save_quality);
    m_quality->setToolTip(tr("The most a clip gets. It gets less if it would not fit the size limit."));
    m_effort = choice("effort", { { tr("Fast"), "fast" }, { tr("Normal"), "normal" },
                                  { tr("Slow (smallest files)"), "slow" } }, m_cfg.save_effort);
    m_effort->setToolTip(tr("How long the processor searches for ways to make the file smaller."));
    m_passes = number("passes", 0, 9, 1, m_cfg.save_passes, QString());
    m_passes->setSpecialValueText(tr("Automatic"));
    m_passes->setToolTip(tr("How often to try again to get close to the size limit with the best "
                            "quality. It takes more only if the clip does not fit yet."));
    m_limit = number("limit", 0, 100000, 25, m_cfg.save_mb, tr(" MB"));
    m_limit->setSpecialValueText(tr("No limit"));
    auto fit = [this] {
        const bool again = m_how->currentData() != "copy";
        for (QWidget *x : { static_cast<QWidget *>(m_codec), static_cast<QWidget *>(m_quality),
                            static_cast<QWidget *>(m_effort) })
            x->setEnabled(again);
        m_passes->setEnabled(again && m_limit->value());
    };
    connect(m_how, &QComboBox::currentIndexChanged, this, fit);
    connect(m_limit, &QSpinBox::valueChanged, this, fit);
    fit();
    m_dir = new QLineEdit(QString::fromUtf8(m_cfg.dir));
    m_dir->setObjectName("dir");
    auto *browse = new QPushButton(tr("Browse…"));
    browse->setAutoDefault(false);
    connect(browse, &QPushButton::clicked, this, [this] {
        QString d = QFileDialog::getExistingDirectory(this, tr("Where clips go"), m_dir->text());
        if (!d.isEmpty())
            m_dir->setText(d);
    });
    auto *row = new QHBoxLayout;
    row->addWidget(m_dir, 1);
    row->addWidget(browse);
    f->addRow(tr("Clip length:"), m_seconds);
    f->addRow(tr("Frame rate:"), m_fps);
    f->addRow(tr("Keep files under:"), m_limit);
    f->addRow(tr("Saving:"), m_how);
    f->addRow(tr("Codec:"), m_codec);
    f->addRow(tr("Quality:"), m_quality);
    f->addRow(tr("Effort:"), m_effort);
    f->addRow(tr("Passes:"), m_passes);
    m_keys = new QKeySequenceEdit(QKeySequence(QString::fromUtf8(m_cfg.shortcut),
                                               QKeySequence::PortableText));
    m_keys->setObjectName("keys");
    m_keys->setClearButtonEnabled(true);
    f->addRow(tr("Folder:"), row);
    f->addRow(tr("Save with:"), m_keys);
#ifndef Q_OS_WIN
    auto *hint = new QLabel(tr("Your desktop asks you to confirm the shortcut. After that, change it "
                               "in the desktop's own shortcut settings."));
    hint->setWordWrap(true);
    f->addRow(QString(), hint);
#endif
    m_login = new QCheckBox(tr("Start recording when I log in"));
    m_login->setObjectName("login");
    m_login->setChecked(startsAtLogin());
    f->addRow(QString(), m_login);
    return w;
}

QWidget *SettingsDialog::audioPage()
{
    auto *w = new QWidget;
    auto *box = new QVBoxLayout(w);
    m_multi = new QRadioButton(tr("Separate tracks"));
    m_multi->setObjectName("multi");
    m_single = new QRadioButton(tr("Single track: everything you hear and your microphone, mixed"));
    m_single->setObjectName("single");
    (m_cfg.single ? m_single : m_multi)->setChecked(true);
    box->addWidget(m_single);
    box->addWidget(m_multi);

    m_tracks = new QWidget;
    auto *t = new QVBoxLayout(m_tracks);
    auto *mix = new QLabel(tr("<b>Track 1: mix.</b> Everything you hear and your microphone. This is "
                              "the one video players play."));
    mix->setWordWrap(true);
    t->addWidget(mix);
    t->addWidget(new QLabel(tr("<b>Track 2: game.</b> Whichever of these is running:")));
    auto *pool = new PoolEditor(CB_GAME_POOL);
    connect(pool, &PoolEditor::changed, this, &SettingsDialog::poolChanged);
    t->addWidget(pool);
    t->addWidget(new QLabel(tr("<b>Track 3: microphone.</b> The default input device.")));
    m_rowsLayout = new QVBoxLayout;
    t->addLayout(m_rowsLayout);
    m_add = new QPushButton(tr("Add a track"));
    m_add->setObjectName("addTrack");
    m_add->setAutoDefault(false);
    connect(m_add, &QPushButton::clicked, this, [this] {
        cb_track_cfg c = {};
        c.source = CB_SRC_APP;
        addTrack(c);
    });
    t->addWidget(m_add, 0, Qt::AlignLeft);
    t->addStretch(1);
    for (int i = 0; i < m_cfg.n_extra; i++)
        addTrack(m_cfg.extra[i]);
    renumber();

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(m_tracks);
    scroll->viewport()->setAutoFillBackground(false); // look like the page around it
    m_tracks->setAutoFillBackground(false);
    box->addWidget(scroll, 1);
    m_tracks->setEnabled(!m_cfg.single);
    connect(m_multi, &QRadioButton::toggled, m_tracks, &QWidget::setEnabled);
    return w;
}

void SettingsDialog::addTrack(const cb_track_cfg &t)
{
    auto *row = new TrackRow(t);
    connect(row, &TrackRow::poolChanged, this, &SettingsDialog::poolChanged);
    connect(row, &TrackRow::removed, this, [this](TrackRow *r) {
        m_rows.removeOne(r);
        r->deleteLater();
        renumber();
    });
    m_rows << row;
    m_rowsLayout->addWidget(row);
    renumber();
}

void SettingsDialog::renumber()
{
    for (int i = 0; i < m_rows.size(); i++)
        m_rows[i]->setNumber(CB_FIXED_TRACKS + i + 1);
    m_add->setEnabled(m_rows.size() < CB_MAX_EXTRA);
}

void SettingsDialog::accept()
{
    char err[768] = "";
    cb_config c = m_cfg, check;
    m_error->hide();
    c.seconds = m_seconds->value();
    c.fps = m_fps->value();
    const bool instant = m_how->currentData() == "copy";
    setText(c.save_codec, (instant ? m_how : m_codec)->currentData().toString());
    setText(c.save_quality, m_quality->currentData().toString());
    setText(c.save_effort, m_effort->currentData().toString());
    c.save_passes = m_passes->value();
    c.save_mb = m_limit->value();
    setText(c.dir, m_dir->text());
    QKeySequence keys = m_keys->keySequence(); // only the first of several strokes
    setText(c.shortcut, keys.isEmpty() ? QString()
                                       : QKeySequence(keys[0]).toString(QKeySequence::PortableText));
    c.single = m_single->isChecked();
    c.n_extra = int(m_rows.size());
    for (int i = 0; i < c.n_extra; i++)
        c.extra[i] = m_rows[i]->value();

    // See whether it reads back before replacing settings that work.
    QDir().mkpath(QFileInfo(configPath()).path());
    QByteArray path = configPath().toUtf8(), trial = path + ".check";
    cb_config_defaults(&check);
    int bad = cb_config_resolve(&c, err, sizeof err) || cb_config_write(&c, trial, err, sizeof err);
    if (!bad && cb_config_load(&check, trial, 0, err, sizeof err)) {
        bad = 1; // "file: line 17: what is wrong": only the end helps here
        QString s = QString::fromUtf8(err);
        qstrncpy(err, s.section(": ", 2).toUtf8().constData(), sizeof err);
    }
    QFile::remove(QString::fromUtf8(trial));
    if (bad || cb_config_write(&c, path, err, sizeof err)) {
        m_error->setText(QString::fromUtf8(err));
        m_error->show();
        return;
    }
    if (m_login->isChecked() != startsAtLogin() && !setStartsAtLogin(m_login->isChecked())) {
        m_error->setText(tr("Saved, but starting at login could not be changed."));
        m_error->show();
        return;
    }
    QDialog::accept();
}
