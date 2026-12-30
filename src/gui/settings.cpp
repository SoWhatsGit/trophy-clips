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
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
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

SettingsDialog::SettingsDialog(QWidget *parent, const QString &encoder) : QDialog(parent)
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
    resize(620, 700);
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
    const bool instant = !strcmp(m_cfg.save_codec, "copy");
    m_how = choice("how", { { tr("Efficient"), "compress" }, { tr("Instant"), "copy" } }, instant ? "copy" : "compress");
    m_how->setToolTip(tr("Efficient: the processor compresses the clip again after you save. Smaller "
                         "files, but it takes a while.\n"
                         "Instant: kept as the graphics card recorded it, at a bitrate that suits "
                         "the size limit."));
    m_codec = choice("codec", { { tr("H.265 (small, for editing)"), "hevc" }, { tr("AV1 (smallest)"), "av1" }, { tr("H.264 (opens everywhere)"), "h264" } }, instant ? "hevc" : m_cfg.save_codec);
    m_codec->setToolTip(tr("Some video editors cannot open AV1, Premiere Pro among them. H.264 opens "
                           "everywhere, but its files are larger."));
    m_quality = choice("quality", { { tr("High"), "high" }, { tr("Medium"), "balanced" }, { tr("Low"), "small" } }, m_cfg.save_quality);
    m_quality->setToolTip(tr("How good a clip may look, and how long saving it may take: about 5 times as "
                             "long as the clip, 3 times, or as long as the clip itself. A slow "
                             "computer may need more.\n"
                             "It looks less good if it would not fit the size limit."));
    m_limit = number("limit", 0, 100000, 25, m_cfg.save_mb, tr(" MB"));
    m_limit->setSpecialValueText(tr("No limit"));
    m_memory = number("memory", 0, 1 << 17, 256, m_cfg.max_mb, tr(" MB"));
    m_memory->setSpecialValueText(tr("Automatic"));
    m_memory->setToolTip(tr("How much the recording may take in memory while it waits to be saved. "
                            "Automatic is right for nearly everybody: almost lossless, but no more than "
                            "an eighth of your computer's memory. A number can only make that less.\n"
                            "More does not make the files larger or smaller: \"Efficient\" clips are "
                            "made from a better recording then, which shows most in fast scenes."));
    m_queue = number("queue", 0, 1 << 17, 256, m_cfg.queue_mb, tr(" MB"));
    m_queue->setSpecialValueText(tr("Automatic"));
    m_queue->setToolTip(tr("How much memory clips may take that are being saved or wait for their turn. What does "
                           "not fit waits on your drive and comes back when it is its turn, so no clip gets worse.\n"
                           "The clip that is being saved is always in memory, even if it is larger than this."));
    auto *plenty = new QLabel;
    plenty->setObjectName("plenty");
    plenty->setWordWrap(true);
    auto explain = [this, plenty]
    {
        cb_config c = m_cfg;
        char err[256];
        c.seconds = m_seconds->value();
        c.fps = m_fps->value();
        c.max_mb = m_memory->value();
        qstrncpy(c.save_codec, "hevc", sizeof c.save_codec);
        cb_config_resolve(&c, err, sizeof err);
        cb_load l;
        cb_load_now(&l);
        cb_config_auto_memory(&c, l.total);
        const QScreen *s = QGuiApplication::primaryScreen();
        const QSize px = s ? s->size() * s->devicePixelRatio() : QSize(1920, 1080);
        const int enough = cb_config_plenty_kbps(px.width(), px.height(), c.fps);
        // What it takes comes first: people see it in their system, and wonder.
        const int most = cb_config_memory_mb(&c, qMin(cb_config_video_kbps(&c), enough));
        c.queue_mb = m_queue->value();
        const int queue = cb_config_queue_mb(&c, l.total);
        QString text = tr("Recording takes up to about %1. Clips that are being saved or wait take up to %2 more; the rest of them waits on your drive.")
                           .arg(amount(most), amount(queue));
        if (m_how->currentData() != "copy")
            text += " " + tr("Compressing a clip needs another 1 to 3 GB until it is done.");
        if (m_how->currentData() != "copy" && c.max_mb > c.auto_mb)
            text += " " + tr("It is never more than an eighth of this computer's memory, which is %1.").arg(amount(c.auto_mb));
        if (l.total > 0 && (double(most) + queue) * (1 << 20) > double(l.total) / 2)
            text += " " + tr("<b>That is a lot for this computer, which has %1.</b>").arg(tr("%1 GB").arg(qRound(double(l.total) / (1 << 30))));
        if (m_how->currentData() != "copy")
            text += " " + (cb_config_video_kbps(&c) >= enough ? tr("The recording is almost lossless.")
                                                              : tr("The recording is almost lossless from %1 on, which few need.")
                                                                    .arg(amount((cb_config_memory_mb(&c, enough) + 99) / 100 * 100)));
        plenty->setText(text);
    };
    for (QSpinBox *x : { m_seconds, m_fps, m_memory, m_queue })
        connect(x, &QSpinBox::valueChanged, this, explain);
    connect(m_how, &QComboBox::currentIndexChanged, this, explain);
    explain();
    auto fit = [this]
    {
        const bool again = m_how->currentData() != "copy";
        for (QWidget *x : { static_cast<QWidget *>(m_codec), static_cast<QWidget *>(m_quality) })
            x->setEnabled(again);
    };
    connect(m_how, &QComboBox::currentIndexChanged, this, fit);
    fit();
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
    f->addRow(tr("Clip length:"), m_seconds);
    f->addRow(tr("Frame rate:"), m_fps);
    f->addRow(tr("Recording:"), m_light);
    f->setRowVisible(m_light, m_cfg.light || encoder == "libx264"); // the only one it is for
    f->addRow(tr("Recording memory:"), m_memory);
    f->addRow(tr("Waiting clips:"), m_queue);
    f->addRow(QString(), plenty);
    f->addRow(tr("Keep files under:"), m_limit);
    f->addRow(tr("Saving:"), m_how);
    f->addRow(tr("Codec:"), m_codec);
    f->addRow(tr("Quality:"), m_quality);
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
    cb_focus f = { "hl2", "Team Fortress 2" }, none = {};
    tm now;
    cb_local_time(&now);
    cb_name_expand(pattern, &now, &f, game, sizeof game);
    cb_name_expand(pattern, &now, &none, other, sizeof other);
    const QString folder = m_folders->currentData().toString();
    QString text = folder == "title" ? "Team Fortress 2/" : folder == "app" ? "hl2/"
                                                                            : "";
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
    const bool instant = m_how->currentData() == "copy";
    setText(c.save_codec, (instant ? m_how : m_codec)->currentData().toString());
    setText(c.save_quality, m_quality->currentData().toString());
    c.save_mb = m_limit->value();
    c.max_mb = m_memory->value();
    c.queue_mb = m_queue->value();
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
    if (m_login->isChecked() != startsAtLogin() && !setStartsAtLogin(m_login->isChecked()))
    {
        m_error->setText(tr("Saved, but starting at login could not be changed."));
        m_error->show();
        return;
    }
    QDialog::accept();
}
