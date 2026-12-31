// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/settings.h"
#ifdef Q_OS_WIN
#include "gui/update.h"
#endif

#include <cmath>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScreen>
#include <QRadioButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

// ---- RunningApps

RunningApps::RunningApps(QObject *parent) : QObject(parent)
{
    // The command line tool knows what is playing, even while not recording.
    connect(&m_tool, &QProcess::finished, this, [this]
    {
        m_apps.clear();
        for (const QByteArray &line : m_tool.readAllStandardOutput().split('\n'))
        {
            QString app = QString::fromUtf8(line.split('\t').first());
            if (!app.isEmpty() && !m_apps.contains(app))
                m_apps << app;
        }
        emit updated(m_apps);
    });
    connect(&m_timer, &QTimer::timeout, this, &RunningApps::look);
    m_timer.start(2000);
    look();
}

RunningApps::~RunningApps()
{
    m_tool.disconnect(this);
    m_tool.kill();
    m_tool.waitForFinished(500);
}

void RunningApps::look()
{
    if (m_tool.state() == QProcess::NotRunning)
        m_tool.start(recorderProgram(), { "apps", "--plain" });
}

// ---- AppPicker

AppPicker::AppPicker(bool several, QWidget *parent) : QComboBox(parent), m_several(several)
{
    setEditable(true);
    setInsertPolicy(QComboBox::NoInsert);
    lineEdit()->setPlaceholderText(several ? tr("Pick or type names")
                                           : tr("Pick a running application or type a name"));
    if (!several)
        return;
    setCompleter(nullptr); // it would turn "discord" into one of Discord's programs
    connect(this, &QComboBox::activated, this, [this](int i)
    {
        const QString app = itemText(i);
        QStringList all;
        for (const QString &s : m_before.split(','))
            if (!s.trimmed().isEmpty())
                all << s.trimmed();
        if (!all.isEmpty() && app.contains(all.last(), Qt::CaseInsensitive))
            all.removeLast(); // the start of a name, now complete
        if (!all.contains(app, Qt::CaseInsensitive))
            all << app;
        setCurrentIndex(-1);
        setEditText(all.join(", "));
        m_before = currentText();
    });
    connect(lineEdit(), &QLineEdit::textEdited, this, [this](const QString &s)
    {
        m_before = s;
    });
}

void AppPicker::offer(const QStringList &apps)
{
    QStringList shown;
    for (int i = 0; i < count(); i++)
        shown << itemText(i);
    if (apps == shown || view()->isVisible())
        return;
    const QString typed = currentText(); // refilling must not eat it
    const int cursor = lineEdit()->cursorPosition();
    clear();
    addItems(apps);
    setCurrentIndex(-1);
    setEditText(typed);
    lineEdit()->setCursorPosition(cursor);
}

void AppPicker::showPopup()
{
    m_before = currentText();
    QComboBox::showPopup();
}

// Only the open list picks: a turn of the wheel must not replace what was typed.
void AppPicker::keyPressEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Down)
        showPopup();
    else
        QComboBox::keyPressEvent(e);
}

void AppPicker::wheelEvent(QWheelEvent *e)
{
    e->ignore();
}

// ---- ShortcutEdit

static Qt::KeyboardModifier modifier(int key)
{
    switch (key)
    {
    case Qt::Key_Control: return Qt::ControlModifier;
    case Qt::Key_Shift: return Qt::ShiftModifier;
    case Qt::Key_Alt: return Qt::AltModifier;
    case Qt::Key_Meta:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R: return Qt::MetaModifier;
    default: return Qt::NoModifier;
    }
}

// "Ctrl+Shift+"
static QString modifierText(Qt::KeyboardModifiers m)
{
    QString s = QKeySequence(QKeyCombination(m, Qt::Key_A)).toString(QKeySequence::NativeText);
    s.chop(1);
    return s;
}

ShortcutEdit::ShortcutEdit(const QKeySequence &keys, QWidget *parent) : QKeySequenceEdit(keys, parent)
{
    setClearButtonEnabled(true);
}

void ShortcutEdit::showHeld()
{
    if (m_held)
        findChild<QLineEdit *>()->setText(modifierText(m_held));
    else
        setKeySequence(keySequence()); // shows it again
}

void ShortcutEdit::keyPressEvent(QKeyEvent *e)
{
    const int key = e->key();
    if (Qt::KeyboardModifier m = modifier(key))
    {
        m_held = (e->modifiers() | m) & ~Qt::KeyboardModifiers(Qt::KeypadModifier);
        m_alone = m_held;
        showHeld();
        return;
    }
    if (!key || key == Qt::Key_unknown || key == Qt::Key_AltGr)
        return;
    m_held = m_alone = {};
    if (!e->modifiers() && (key == Qt::Key_Backspace || key == Qt::Key_Delete))
    {
        clear();
        emit problem(QString());
        return;
    }
    if (!(e->modifiers() & ~Qt::KeyboardModifiers(Qt::KeypadModifier)) &&
        (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape))
    {
        showHeld();
        e->ignore(); // the dialog's
        return;
    }
    const QKeySequence before = keySequence();
    clear();
    QKeySequenceEdit::keyPressEvent(e); // knows which key makes a "!" on this keyboard
    const QKeySequence now = keySequence();
    char err[160] = "";
    cb_hotkey h;
    const bool ok = !now.isEmpty() &&
                    cb_hotkey_parse(&h, now.toString(QKeySequence::PortableText).toUtf8(), err, sizeof err) > 0;
    setKeySequence(ok ? now : before); // also ends Qt's wait for a second stroke
    emit problem(ok || *err ? QString::fromUtf8(err) : tr("That key cannot be used here."));
}

void ShortcutEdit::keyReleaseEvent(QKeyEvent *e)
{
    if (Qt::KeyboardModifier m = modifier(e->key()); m && m_held)
    {
        m_held &= ~Qt::KeyboardModifiers(m);
        showHeld();
        if (!m_held)
            emit problem(tr("Only %1 arrived here. If you pressed another key with it, a program "
                            "already uses that shortcut: try a different one.")
                             .arg(modifierText(m_alone).chopped(1)));
    }
    e->accept();
}

void ShortcutEdit::focusOutEvent(QFocusEvent *e)
{
    m_held = m_alone = {};
    QKeySequenceEdit::focusOutEvent(e);
}

// ---- PoolEditor

PoolEditor::PoolEditor(const QString &pool, RunningApps *running, QWidget *parent)
    : QWidget(parent), m_name(pool), m_running(running)
{
    m_list = new QListWidget;
    m_list->setObjectName("poolList");
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setFixedHeight(130);
    m_hint = new QLabel(tr("Empty for now, so this track gets every application that no other "
                           "track has."));
    m_hint->setWordWrap(true);
    m_new = new AppPicker(false);
    m_new->setObjectName("poolNew");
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

    connect(add, &QPushButton::clicked, this, [this]
    {
        edit(m_new->currentText(), true);
    });
    connect(m_remove, &QPushButton::clicked, this, [this]
    {
        if (auto *item = m_list->currentItem())
            edit(item->text(), false);
    });
    connect(m_list, &QListWidget::currentRowChanged, this,
            [this](int r)
    {
        m_remove->setEnabled(r >= 0);
    });

    connect(m_running, &RunningApps::updated, this, &PoolEditor::offer);
    reload();
    offer();
}

PoolEditor::~PoolEditor()
{
    cb_pool_free(&m_pool);
}

void PoolEditor::offer()
{
    QStringList apps;
    for (const QString &app : m_running->apps())
        if (!cb_pool_has(&m_pool, app.toUtf8()))
            apps << app;
    m_new->offer(apps);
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
    if (r < 0)
    {
        m_hint->setText(QString::fromUtf8(err));
        m_hint->show();
        return;
    }
    if (add)
    {
        m_new->removeItem(m_new->findText(app));
        m_new->setCurrentIndex(-1);
        m_new->clearEditText();
    }
    if (r > 0)
        emit changed();
}

// ---- TrackRow

static const struct
{
    cb_source source;
    const char *label;
} kSources[] = {
    { CB_SRC_APP, QT_TRANSLATE_NOOP("TrackRow", "Applications") },
    { CB_SRC_POOL, QT_TRANSLATE_NOOP("TrackRow", "Pool") },
    { CB_SRC_REST, QT_TRANSLATE_NOOP("TrackRow", "Everything else") },
    { CB_SRC_DESKTOP, QT_TRANSLATE_NOOP("TrackRow", "Everything") },
};

TrackRow::TrackRow(const cb_track_cfg &t, RunningApps *running, QWidget *parent) : QWidget(parent)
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
    m_apps = new AppPicker(true);
    m_apps->setObjectName("trackApps");
    m_apps->setToolTip(tr("Part of the application's name; commas between several"));
    m_apps->offer(running->apps());
    connect(running, &RunningApps::updated, m_apps, &AppPicker::offer);
    m_pool = new QLineEdit;
    m_pool->setObjectName("trackPool");
    m_pool->setPlaceholderText(tr("Pool name"));
    m_pool->setToolTip(tr("Letters, digits, - and _"));
    if (t.source == CB_SRC_APP)
        m_apps->setEditText(QString::fromUtf8(t.match));
    else if (t.source == CB_SRC_POOL)
        m_pool->setText(QString::fromUtf8(t.match));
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
    row->addWidget(m_apps, 1);
    row->addWidget(m_pool, 1);
    row->addWidget(m_edit);
    row->addWidget(del);

    connect(m_source, &QComboBox::activated, this, &TrackRow::sourceChanged);
    connect(m_pool, &QLineEdit::textChanged, this, &TrackRow::sourceChanged);
    connect(del, &QPushButton::clicked, this, [this]
    {
        emit removed(this);
    });
    connect(m_edit, &QPushButton::clicked, this, [this, running]
    {
        QDialog d(this);
        d.setWindowTitle(tr("Pool %1").arg(m_pool->text().trimmed()));
        auto *box = new QVBoxLayout(&d);
        auto *pool = new PoolEditor(m_pool->text().trimmed(), running);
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
    m_apps->setVisible(s == CB_SRC_APP);
    m_pool->setVisible(s == CB_SRC_POOL);
    m_edit->setVisible(s == CB_SRC_POOL);
    m_edit->setEnabled(cb_pool_name_ok(m_pool->text().trimmed().toUtf8()));
}

void TrackRow::setNumber(int n)
{
    m_number->setText(tr("Track %1").arg(n));
}

cb_track_cfg TrackRow::value() const
{
    cb_track_cfg t = {};
    setText(t.name, m_name->text());
    t.source = cb_source(m_source->currentData().toInt());
    if (t.source == CB_SRC_APP)
        setText(t.match, m_apps->currentText());
    else if (t.source == CB_SRC_POOL)
        setText(t.match, m_pool->text());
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
    if (at < 0)
    { // set by hand in the file: keep it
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

SettingsDialog::SettingsDialog(QWidget *parent, const QString &encoder, Updater *updater, QSize recorded) : QDialog(parent), m_recorded(recorded)
{
    char err[768] = "";
    setWindowTitle(tr("Trophy settings"));
    cb_config_defaults(&m_cfg);
    int bad = cb_config_load(&m_cfg, configPath().toUtf8(), 1, err, sizeof err);

    m_running = new RunningApps(this);
    auto *tabs = new QTabWidget;
    tabs->setObjectName("tabs");
    tabs->addTab(videoPage(encoder), tr("Video"));
    tabs->addTab(audioPage(), tr("Audio tracks"));
    tabs->addTab(filesPage(updater), tr("Files and shortcut"));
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
    resize(640, 600);
}

static QString amount(int mb)
{
    return mb < 1000 ? QObject::tr("%1 MB").arg((mb + 5) / 10 * 10) : QObject::tr("%1 GB").arg(mb / 1000., 0, 'f', 1);
}

// Only what people choose. The resolution is the monitor's; everything else has
// a default that suits, and can be set in the config file.
QWidget *SettingsDialog::videoPage(const QString &encoder)
{
    auto *w = new QWidget;
    auto *f = new QFormLayout(w);
    const bool instant = !strcmp(m_cfg.save_codec, "copy");
    m_software = encoder == "libx264";
    m_how = choice("how", { { tr("Efficient"), "compress" }, { tr("Instant"), "copy" } }, instant ? "copy" : "compress");
    auto *about = new QLabel;
    about->setObjectName("about");
    about->setWordWrap(true);
    m_seconds = number("seconds", 5, 3600, 5, m_cfg.seconds, tr(" seconds"));
    m_fps = number("fps", 10, 240, 5, m_cfg.fps, tr(" fps"));
    m_light = new QCheckBox(tr("Lighter, for slower computers"));
    m_light->setObjectName("light");
    m_light->setChecked(m_cfg.light);
    m_light->setToolTip(tr("No graphics card here can record, so the processor does. This takes less "
                           "of it, for an image that is a little less sharp, and records 30 frames "
                           "a second, which you can change."));
    connect(m_light, &QCheckBox::toggled, this, [this, before = m_cfg.fps](bool on)
    {
        m_fps->setValue(on ? qMin(m_fps->value(), 30) : qMax(m_fps->value(), before));
    });
    m_memory = number("memory", 0, 1 << 17, 512, m_cfg.memory_mb, tr(" MB"));
    m_memory->setSpecialValueText(tr("Automatic"));
    m_buffer = choice("buffer", { { tr("Automatic"), "auto" }, { tr("H.264"), "h264" }, { tr("H.265"), "hevc" }, { tr("AV1"), "av1" } }, m_cfg.codec);
    m_codec = choice("codec", { { tr("H.265 (small, for editing)"), "hevc" }, { tr("AV1 (smallest)"), "av1" }, { tr("H.264 (opens everywhere)"), "h264" } }, instant ? m_cfg.efficient_codec : m_cfg.save_codec);
    m_codec->setToolTip(tr("Some video editors cannot open AV1, Premiere Pro among them. H.264 opens "
                           "everywhere, but its files are larger."));
    m_quality = choice("quality", { { tr("High: the most work, looks best"), "high" }, { tr("Medium"), "balanced" }, { tr("Low: the least work, done soonest"), "small" } }, m_cfg.save_quality);
    m_quality->setToolTip(tr("How hard Trophy works on a clip after you save it: more work looks better in a file of the same size. "
                             "How large that is, only \"Keep files under\" decides.\n"
                             "High may take about 6 times as long as the clip, Medium 2.5 times, and Low 1.5 times. A slow "
                             "computer may need more."));
    m_limit = number("limit", 0, 100000, 25, m_cfg.save_mb, tr(" MB"));
    m_limit->setSpecialValueText(tr("No limit"));
    m_plenty = new QLabel;
    m_plenty->setObjectName("plenty");
    m_plenty->setWordWrap(true);

    f->addRow(tr("Saving:"), m_how);
    f->addRow(QString(), about);
    f->addRow(tr("Clip length:"), m_seconds);
    f->addRow(tr("Frame rate:"), m_fps);
    f->addRow(tr("Recording:"), m_light);
    f->addRow(tr("Buffer codec:"), m_buffer);
    f->addRow(tr("Saved codec:"), m_codec);
    f->addRow(tr("Processing level:"), m_quality);
    f->addRow(tr("Keep files under:"), m_limit);
    f->addRow(tr("Memory limit:"), m_memory);
    f->addRow(QString(), m_plenty);
    if (cb_has_nvidia() || qEnvironmentVariableIsSet("TROPHY_SHOW_NVIDIA"))
    {
        char path[600], why[256];
        cb_trial_path(path, sizeof path);
        const bool broken = cb_trial_is_broken(path, why, sizeof why);
        m_noCuda = new QCheckBox(tr("Record without CUDA (experimental)"));
        m_noCuda->setObjectName("noCuda");
        m_noCuda->setChecked(!strcmp(m_cfg.nvidia, "d3d11") && !broken);
        m_noCuda->setToolTip(tr("Frames stay on your NVIDIA card (with Direct3D 11) instead of going through memory and CUDA, which may cost games less. "
                                "Trophy checks its own video after ten seconds, and goes back to CUDA if something is wrong with it.\n"
                                "If you try it, \"Share log\" tells how your games ran either way."));
        f->addRow(tr("NVIDIA:"), m_noCuda);
        if (broken)
        {
            auto *note = new QLabel(tr("It did not work on this computer: %1.").arg(QString::fromUtf8(why)));
            note->setWordWrap(true);
            f->addRow(QString(), note);
        }
    }
    f->setRowVisible(m_light, m_cfg.light || encoder == "libx264"); // the only one it is for

    // Each way to save has its own options, and shows no others.
    auto fit = [this, f, about]
    {
        const bool again = m_how->currentData() != "copy";
        for (QWidget *x : { static_cast<QWidget *>(m_codec), static_cast<QWidget *>(m_quality) })
            f->setRowVisible(x, again);
        qobject_cast<QLabel *>(f->labelForField(m_buffer))->setText(again ? tr("Buffer codec:") : tr("Codec:"));
        about->setText(again ? tr("Clips are compressed again after you save them: small files that look good, ready after a few minutes.")
                             : tr("Clips are kept just as the graphics card recorded them: ready at once, but larger or less good."));
        m_memory->setToolTip((again ? tr("The most that Trophy should take. The recording gets up to half. Clips that wait to be compressed "
                                         "are only on your drive if it all comes to more.\n"
                                         "Automatic is a sixteenth of your computer's memory, and right for nearly everybody. Long clips "
                                         "of fast games may look better with more.")
                                    : tr("The most that the recording may take, which becomes the file. With a number it looks as good as "
                                         "fits, until it is almost lossless, and files are as large.")) +
                             "\n" + tr("It is never more than a quarter of your computer's memory."));
        m_buffer->setToolTip(again ? tr("The format while recording. It says nothing about the saved file. Automatic takes the best one that "
                                        "your graphics card can do: AV1, else H.265, else H.264.\nIf it cannot record the one you choose, "
                                        "Trophy takes another.")
                                   : tr("The format of the recording, and so of the file. Automatic takes H.265 if your graphics card "
                                        "can. Some video editors cannot open AV1, Premiere Pro among them.\n"
                                        "If your graphics card cannot record the one you choose, Trophy takes another."));
        explain();
    };
    connect(m_how, &QComboBox::currentIndexChanged, this, fit);
    for (QSpinBox *x : { m_seconds, m_fps, m_memory, m_limit })
        connect(x, &QSpinBox::valueChanged, this, &SettingsDialog::explain);
    fit();
    return w;
}

QSize screenPixels(QSize size, double screenScale, double windowScale)
{
    return size * (windowScale < screenScale && std::ceil(windowScale) == screenScale ? windowScale : screenScale);
}

bool SettingsDialog::event(QEvent *e)
{
    const bool done = QDialog::event(e);
    if (e->type() == QEvent::DevicePixelRatioChange && m_plenty)
        explain();
    return done;
}

// What it takes: people see it in their system, or on their drive, and wonder.
void SettingsDialog::explain()
{
    const bool instant = m_how->currentData() == "copy";
    cb_config c = m_cfg;
    char err[256];
    c.seconds = m_seconds->value();
    c.fps = m_fps->value();
    c.memory_mb = m_memory->value();
    c.save_mb = m_limit->value();
    qstrncpy(c.save_codec, instant ? "copy" : "hevc", sizeof c.save_codec);
    cb_config_resolve(&c, err, sizeof err);
    cb_load l;
    cb_load_now(&l);
    cb_config_auto_memory(&c, l.total);
    const QScreen *s = QGuiApplication::primaryScreen();
    // Our window may not have been shown yet, but the one before it has.
    const double scale = parentWidget() ? qMin(devicePixelRatioF(), parentWidget()->devicePixelRatioF()) : devicePixelRatioF();
    const QSize px = !m_recorded.isEmpty() ? m_recorded : s ? screenPixels(s->size(), s->devicePixelRatio(), scale)
                                                            : QSize(1920, 1080);
    const int enough = cb_config_plenty_kbps(px.width(), px.height(), c.fps);
    int kbps = cb_config_ring_mb(&c) ? qMin(cb_config_video_kbps(&c), enough) : cb_config_video_kbps(&c);
    kbps = qMin(kbps, cb_config_most_kbps(px.width(), px.height()));
    if (m_software && !(instant && c.memory_mb)) // as in venc.c
        kbps = qMin(kbps, c.bitrate_kbps);
    const int recording = cb_config_memory_mb(&c, kbps), all = cb_config_most_mb(&c);

    QString text;
    const int allowed = c.quarter_mb, wish = 2 * cb_config_memory_mb(&c, enough);
    if (instant)
    {
        text = tr("The recording takes up to about %1 of memory.").arg(amount(recording));
        const int file = int(qint64(kbps) * c.seconds / 8000);
        text += " " + tr("It is recorded at %1 Mbit/s, so a clip of %2 seconds is a file of about %3.").arg(QLocale().toString(kbps / 1000., 'f', kbps < 9950 ? 1 : 0)).arg(c.seconds).arg(amount(c.save_mb ? qMin(file, c.save_mb) : file));
        cb_config free = c;
        free.save_mb = 0;
        if (cb_config_video_kbps(&free) > cb_config_video_kbps(&c))
            text += " " + tr("The size limit does not allow more.");
        else if (kbps >= enough)
            text += " " + tr("That is almost lossless.");
        else
            text += " " + tr("With more memory it looks better, and files are larger.");
    }
    else
    {
        text = tr("The recording takes up to about %1 of memory.").arg(amount(recording));
        text += " " + (kbps >= enough   ? tr("It is almost lossless.")
                       : m_software     ? QString()
                       : wish > allowed ? tr("Shorter clips would look a little better.")
                                        : tr("It would be almost lossless with a limit of %1.").arg(amount((wish + 99) / 100 * 100)));
        text += " " + tr("After you save, clips wait on your drive if Trophy takes more than %1. The one that is being compressed "
                         "stays in memory, and needs another 1 to 3 GB until it is done.")
                          .arg(amount(all));
    }
    if (m_memory->value() > allowed)
        text += " " + tr("Trophy never takes more than a quarter of this computer's memory, which is %1.").arg(amount(allowed));
    m_plenty->setText(text);
}

QWidget *SettingsDialog::filesPage(Updater *updater)
{
    auto *w = new QWidget;
    auto *f = new QFormLayout(w);
    m_dir = new QLineEdit(QString::fromUtf8(m_cfg.dir));
    m_dir->setObjectName("dir");
    auto *browse = new QPushButton(tr("Browse…"));
    browse->setAutoDefault(false);
    connect(browse, &QPushButton::clicked, this, [this]
    {
        QString d = QFileDialog::getExistingDirectory(this, tr("Where clips go"), m_dir->text());
        if (!d.isEmpty())
            m_dir->setText(d);
    });
    auto *row = new QHBoxLayout;
    row->addWidget(m_dir, 1);
    row->addWidget(browse);
    m_keys = new ShortcutEdit(QKeySequence(QString::fromUtf8(m_cfg.shortcut),
                                           QKeySequence::PortableText));
    m_keys->setObjectName("keys");
    auto *problem = new QLabel;
    problem->setObjectName("keysProblem");
    problem->setWordWrap(true);
    problem->hide();
    connect(m_keys, &ShortcutEdit::problem, problem, [problem](const QString &text)
    {
        problem->setText(text);
        problem->setVisible(!text.isEmpty());
    });
    f->addRow(tr("Folder:"), row);

    m_name = new QLineEdit(QString::fromUtf8(m_cfg.name));
    m_name->setObjectName("name");
    m_name->setMaxLength(int(sizeof m_cfg.name) - 1);
    auto *insert = new QPushButton(tr("Insert"));
    insert->setAutoDefault(false);
    auto *menu = new QMenu(insert);
    menu->setObjectName("tokens");
    const QList<QPair<QString, QString>> tokens = {
        { "{title}", tr("Game") }, { "{app}", tr("Program of the game") }, { "{date}", tr("Date") }, { "{time}", tr("Time") }, { "{year}", tr("Year") }, { "{month}", tr("Month") }, { "{day}", tr("Day") }, { "{hour}", tr("Hour") }, { "{minute}", tr("Minute") }, { "{second}", tr("Second") }
    };
    for (const auto &t : tokens)
        menu->addAction(t.second, this, [this, t]
        {
            m_name->insert(t.first);
            m_name->setFocus();
        });
    insert->setMenu(menu);
    auto *names = new QHBoxLayout;
    names->addWidget(m_name, 1);
    names->addWidget(insert);
    f->addRow(tr("File names:"), names);
    m_example = new QLabel;
    m_example->setObjectName("example");
    m_example->setWordWrap(true);
    m_example->setTextFormat(Qt::PlainText);
    f->addRow(QString(), m_example);
    m_folders = new QComboBox;
    m_folders->setObjectName("folders");
    m_folders->addItem(tr("One for each game, by its title"), "title");
    m_folders->addItem(tr("One for each game, by its program"), "app");
    m_folders->addItem(tr("None"), "off");
    m_folders->setCurrentIndex(m_folders->findData(QString::fromUtf8(m_cfg.game_folders)));
    m_folders->setToolTip(tr("A game is any program on the list of track 2, or one that fills the "
                             "screen and is not a browser, a player or the like."));
    f->addRow(tr("Subfolders:"), m_folders);
    connect(m_name, &QLineEdit::textChanged, this, &SettingsDialog::showExample);
    connect(m_folders, &QComboBox::currentIndexChanged, this, &SettingsDialog::showExample);
    showExample();
    f->addRow(tr("Save with:"), m_keys);
    f->addRow(QString(), problem);
#ifndef Q_OS_WIN
    auto *hint = new QLabel(tr("Your desktop asks you to confirm the shortcut. After that, change it "
                               "in the desktop's own shortcut settings."));
    hint->setWordWrap(true);
    f->addRow(QString(), hint);
#endif
    m_sounds = new QCheckBox(tr("Play a sound when a clip is saved"));
    m_sounds->setObjectName("sounds");
    m_sounds->setChecked(m_cfg.sounds);
    m_sounds->setToolTip(tr("Two rising notes: the clip is saved. Two falling ones: that did not work. "
                            "You hear it at the start of the next clip too, but only on the first audio track."));
    f->addRow(QString(), m_sounds);
    m_login = new QCheckBox(tr("Start recording when I log in"));
    m_login->setObjectName("login");
    m_login->setChecked(startsAtLogin());
    f->addRow(QString(), m_login);
#ifdef Q_OS_WIN
    if (updater)
    {
        m_updates = new QCheckBox(tr("Update Trophy automatically"));
        m_updates->setObjectName("updates");
        m_updates->setChecked(m_cfg.updates);
        m_updates->setToolTip(tr("Asks GitHub once a day for a new version, downloads it while you are not playing, and installs it the "
                                 "next time Trophy opens. Never while you record."));
        auto *look = new QPushButton(tr("Look now"));
        look->setAutoDefault(false);
        auto *line = new QHBoxLayout;
        line->addWidget(m_updates, 1);
        line->addWidget(look);
        f->addRow(tr("Version %1:").arg(TROPHY_VERSION), line);
        auto *said = new QLabel(updater->said());
        said->setObjectName("updateSaid");
        said->setWordWrap(true);
        f->addRow(QString(), said);
        connect(look, &QPushButton::clicked, updater, &Updater::look);
        connect(updater, &Updater::changed, said, [updater, said]
        {
            said->setText(updater->said());
        });
    }
#endif
    return w;
}

void SettingsDialog::showExample()
{
    const QByteArray pattern = m_name->text().trimmed().toUtf8();
    char err[256], game[128], other[128];
    if (cb_name_check(pattern, err, sizeof err))
    {
        m_example->setText(QString::fromUtf8(err));
        return;
    }
#ifdef Q_OS_WIN
    cb_focus f = { "hl", "Counter-Strike" }, none = {};
#else
    cb_focus f = { "hl_linux", "Counter-Strike" }, none = {};
#endif
    tm now;
    cb_local_time(&now);
    cb_name_expand(pattern, &now, &f, game, sizeof game);
    cb_name_expand(pattern, &now, &none, other, sizeof other);
    const QString folder = m_folders->currentData().toString();
    QString text;
    if (folder != "off")
        text = QString::fromUtf8(folder == "app" ? f.app : f.game) + "/";
    text += QString::fromUtf8(game) + ".mp4";
    if (strcmp(game, other) || folder != "off")
        text += "\n" + tr("%1.mp4 if no game is in front").arg(QString::fromUtf8(other));
    m_example->setText(text);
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
    auto *pool = new PoolEditor(CB_GAME_POOL, m_running);
    connect(pool, &PoolEditor::changed, this, &SettingsDialog::poolChanged);
    t->addWidget(pool);
    t->addWidget(new QLabel(tr("<b>Track 3: microphone.</b> The default input device.")));
    m_rowsLayout = new QVBoxLayout;
    t->addLayout(m_rowsLayout);
    m_add = new QPushButton(tr("Add a track"));
    m_add->setObjectName("addTrack");
    m_add->setAutoDefault(false);
    connect(m_add, &QPushButton::clicked, this, [this]
    {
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
    auto *row = new TrackRow(t, m_running);
    connect(row, &TrackRow::poolChanged, this, &SettingsDialog::poolChanged);
    connect(row, &TrackRow::removed, this, [this](TrackRow *r)
    {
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
    c.light = m_light->isChecked();
    c.sounds = m_sounds->isChecked();
    if (m_updates)
        c.updates = m_updates->isChecked();
    const bool tryNvidia = m_noCuda && m_noCuda->isChecked();
    if (m_noCuda)
        setText(c.nvidia, tryNvidia ? "d3d11" : "cuda");
    const bool instant = m_how->currentData() == "copy";
    setText(c.save_codec, (instant ? m_how : m_codec)->currentData().toString());
    setText(c.efficient_codec, m_codec->currentData().toString());
    setText(c.codec, m_buffer->currentData().toString());
    setText(c.save_quality, m_quality->currentData().toString());
    c.save_mb = m_limit->value();
    c.memory_mb = m_memory->value();
    setText(c.dir, m_dir->text());
    setText(c.name, m_name->text());
    setText(c.game_folders, m_folders->currentData().toString());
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
    if (!bad && cb_config_load(&check, trial, 0, err, sizeof err))
    {
        bad = 1; // "file: line 17: what is wrong": only the end helps here
        QString s = QString::fromUtf8(err);
        qstrncpy(err, s.section(": ", 2).toUtf8().constData(), sizeof err);
    }
    QFile::remove(QString::fromUtf8(trial));
    if (bad || cb_config_write(&c, path, err, sizeof err))
    {
        m_error->setText(QString::fromUtf8(err));
        m_error->show();
        return;
    }
    LOGN("the settings were changed");
    char broken[600], why[256];
    cb_trial_path(broken, sizeof broken);
    if (tryNvidia && cb_trial_is_broken(broken, why, sizeof why)) // it was off then, and somebody wants it on
        cb_trial_again(broken);
    if (m_login->isChecked() != startsAtLogin() && !setStartsAtLogin(m_login->isChecked()))
    {
        m_error->setText(tr("Saved, but starting at login could not be changed."));
        m_error->show();
        return;
    }
    QDialog::accept();
}
