// SPDX-License-Identifier: GPL-3.0-or-later
// What people send when something is wrong. Most of them are not technical, so it is one
// text to paste, with everything in it but nothing that says who they are.
#include "gui/core.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMap>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QScreen>
#include <QSet>
#include <QSysInfo>

QString withoutNames(QString text, const QString &home, const QString &user)
{
    // Folders, however their slashes are written. The user's name may be in others too.
    if (home.size() > 1)
    {
        QStringList parts;
        for (const QString &p : QDir::fromNativeSeparators(home).split('/'))
            parts << QRegularExpression::escape(p);
        text.replace(QRegularExpression(parts.join("[/\\\\]+"), QRegularExpression::CaseInsensitiveOption), "~");
    }
    if (user.size() > 1)
        text.replace(QRegularExpression("(?<![\\w])" + QRegularExpression::escape(user) + "(?![\\w])",
                                        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption),
                     "(name)");
    return text;
}

static QStringList lines(const QString &path, int last)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    f.seek(qMax<qint64>(0, f.size() - (4 << 20)));
    QStringList l = QString::fromUtf8(f.readAll()).remove('\r').split('\n', Qt::SkipEmptyParts);
    return l.mid(qMax(0, int(l.size()) - last));
}

// "2026-12-28 13:05:11.123 recorder: warning: text"
static const int kStamp = 24;

static bool trouble(const QString &line)
{
    int at = line.indexOf(": ", kStamp);
    return at > 0 && (line.mid(at + 2).startsWith("error: ") || line.mid(at + 2).startsWith("warning: "));
}

// The same trouble over and over is one line, with how often and until when.
static QStringList whatWentWrong(const QStringList &diary, int last)
{
    QStringList out;
    QString text, until;
    int times = 0;
    auto done = [&]
    {
        if (times > 1)
            out.last() += QString(" (%1 times, until %2)").arg(times).arg(until);
    };
    for (int i = 0; i < diary.size(); i++)
    {
        const QString &l = diary[i];
        if (!trouble(l))
            continue;
        static const QRegularExpression digits("\\d+");
        QString same = l.mid(kStamp).replace(digits, "#");
        if (times && same == text)
        {
            until = l.left(kStamp - 5);
            times++;
            continue;
        }
        done();
        text = same;
        times = 1;
        out << l;
        // Where it crashed is on the lines after it, which have no time.
        for (int k = i + 1; l.contains("error: crashed: ") && k < diary.size() && k < i + 40 && !diary[k].startsWith("20"); k++)
            out << "    " + diary[k].trimmed();
    }
    done();
    return out.mid(qMax(0, int(out.size()) - last));
}

static QStringList computer()
{
    char text[4096];
    cb_computer(text, sizeof text);
    QStringList out = QString::fromUtf8(text).split('\n', Qt::SkipEmptyParts);
#ifndef Q_OS_WIN // which has told its monitors already
    if (qGuiApp)
        for (const QScreen *s : QGuiApplication::screens())
            out << QString("Screen: %1, %2×%3 at %4 Hz, scaled by %5%6")
                       .arg(s->name())
                       .arg(qRound(s->size().width() * s->devicePixelRatio()))
                       .arg(qRound(s->size().height() * s->devicePixelRatio()))
                       .arg(s->refreshRate(), 0, 'f', 0)
                       .arg(s->devicePixelRatio())
                       .arg(s == QGuiApplication::primaryScreen() ? ", the primary one" : "");
#endif
    char started[32];
    cb_boot_stamp(started, sizeof started);
    out << "Computer started: " + QString::fromUtf8(started);
    if (qGuiApp)
        out << "Installed in: " + QCoreApplication::applicationDirPath();
    // What changes how drivers and Trophy work.
    static const QRegularExpression wanted("^(TROPHY_|MESA_|LIBVA_|LIBGL_|__GL|__EGL|__NV|NVD_|RADV_|AMD_|DRI_PRIME|EGL_|PIPEWIRE_|QT_QPA|QT_SCALE|SVT_)");
    for (const QString &v : QProcessEnvironment::systemEnvironment().toStringList())
        if (wanted.match(v).hasMatch())
            out << "Environment: " + v;
    return out;
}

static QString cell(const QString &text, int width)
{
    return text.leftJustified(width) + ' ';
}

// Every clip in the order they were taken on, from the diary.
static QStringList clips(const QStringList &diary, int last)
{
    struct Clip
    {
        QString asked, length, size, limit, before, waited, work, file, name, result = "not finished";
        int tries = 0;
    };
    static const QRegularExpression
        about("^clip (\\d+): (.*)$"),
        asked("^asked for; ([\\d.]+) s, (\\d+) MB in memory, at most (\\d+) MB as a file; (\\d+) before it;.* called '(.*)' in '"),
        turn("^it is its turn after ([\\d.]+) s"),
        end("^(finished|failed) after ([\\d.]+) s of work"),
        saved("^saved .*: ([\\d.]+) MB, from ");
    static const QRegularExpression
        who("^.{23} (recorder|finish-\\d+): (.*)$"),
        before("^is from before, ([\\d.]+) s, (\\d+) MB on the drive; called '(.*)' in '"),
        on("^\\d+ clips are not done; going on with them as (finish-\\d+)$");
    struct Program
    { // each counts its clips on its own
        QMap<int, Clip> now;
        int running = 0;
    };
    QStringList out;
    QMap<QString, Program> programs;
    auto flush = [&](const QString &name)
    {
        const QMap<int, Clip> now = programs.take(name).now;
        for (auto i = now.cbegin(); i != now.cend(); ++i)
            out << (cell(QString::number(i.key()), 4) + cell(i->asked, 19) + cell(i->length, 9) + cell(i->size, 10) + cell(i->limit, 8) +
                    cell(i->before, 6) + cell(i->waited, 9) + cell(i->work, 9) + cell(QString::number(i->tries), 5) + cell(i->file, 10) +
                    cell(i->result, 12) + i->name);
    };
    for (const QString &l : diary)
    {
        QRegularExpressionMatch m = who.match(l), n;
        if (!m.hasMatch())
            continue;
        const QString name = m.captured(1), text = m.captured(2);
        if (text.contains(" starts recording"))
            flush(name); // the numbers begin again
        if ((n = on.match(text)).hasMatch())
        { // the recording has ended, and another one may begin meanwhile
            flush(n.captured(1));
            programs[n.captured(1)] = programs.take(name);
            continue;
        }
        QMap<int, Clip> &now = programs[name].now;
        int &running = programs[name].running;
        m = about.match(text);
        if (m.hasMatch())
        {
            int id = m.captured(1).toInt();
            QString what = m.captured(2);
            Clip &c = now[id];
            if ((n = asked.match(what)).hasMatch())
            {
                c.asked = l.left(19);
                c.length = n.captured(1) + " s";
                c.size = n.captured(2) + " MB";
                c.limit = n.captured(3) == "0" ? QString("none") : n.captured(3) + " MB";
                c.before = n.captured(4);
                c.name = n.captured(5);
                c.result = "waiting";
            }
            else if ((n = before.match(what)).hasMatch())
            {
                c.asked = "(from before)";
                c.length = n.captured(1) + " s";
                c.size = n.captured(2) + " MB";
                c.name = n.captured(3);
                c.result = "waiting";
            }
            else if ((n = turn.match(what)).hasMatch())
            {
                running = id;
                c.waited = n.captured(1) + " s";
                c.result = "not finished";
            }
            else if ((n = end.match(what)).hasMatch())
            {
                c.result = n.captured(1);
                c.work = n.captured(2) + " s";
            }
        }
        else if (running && text.startsWith("try "))
        {
            now[running].tries++;
        }
        else if (running && (n = saved.match(text)).hasMatch())
        {
            now[running].file = n.captured(1) + " MB";
        }
    }
    for (const QString &name : programs.keys())
        flush(name);
    if (out.isEmpty())
        return { "none" };
    out = out.mid(qMax(0, int(out.size()) - last));
    out.prepend(cell("Nr", 4) + cell("Asked for", 19) + cell("Length", 9) + cell("In memory", 10) + cell("Limit", 8) + cell("Before", 6) +
                cell("Waited", 9) + cell("Work", 9) + cell("Tries", 5) + cell("File", 10) + cell("Result", 12) + "Name");
    return out;
}

// The regular readings, from the diary.
static QStringList readings(const QStringList &diary, int last)
{
    static const QRegularExpression
        memory("^memory: Trophy has ([\\d.]+) GB, ([\\d.]+) of it swapped out \\(([\\d.]+) recorded, ([\\d.]+) in (\\d+) clips.*\\); ([\\d.]+) of [\\d.]+ GB free, swap ([\\d.]+)"),
        work("^work: ([\\d.]+) frames a second, ([\\d.]+) of them new, (\\d+) left out so far, the slowest took (\\d+) ms; processor: Trophy ([\\d.]+) threads, all programs (\\d+)%; (-?[\\d.]+)");
    static const int wide[] = { 19, 6, 7, 8, 8, 5, 8, 9, 6, 6, 7, 7, 7, 5, 8 };
    QStringList out;
    for (const QString &l : diary)
    {
        int at = l.indexOf(" recorder: ");
        if (at < 0)
            continue;
        QString text = l.mid(at + 11);
        if (text.contains(" starts recording"))
            out << l.left(19) + " --- recording starts ---";
        QRegularExpressionMatch m = memory.match(text);
        if (m.hasMatch())
        {
            QString row = cell(l.left(19), wide[0]);
            for (int i = 1; i <= 7; i++)
                row += cell(m.captured(i), wide[i]);
            out << row;
        }
        else if ((m = work.match(text)).hasMatch() && !out.isEmpty())
        {
            for (int i = 1; i <= 7; i++)
                out.last() += cell(m.captured(i), wide[7 + i]);
        }
    }
    if (out.isEmpty())
        return { "none" };
    out = out.mid(qMax(0, int(out.size()) - last));
    static const char *const head[] = { "Time", "Trophy", "swapped", "recorded", "in clips", "clips", "PC free", "swap free",
                                        "fps", "new", "dropped", "slowest", "threads", "CPU%", "disk free" };
    QString names;
    for (int i = 0; i < 15; i++)
        names += cell(head[i], wide[i]);
    out.prepend(names);
    out.prepend("Memory and drive in GB; dropped frames in all; the slowest frame in ms; processor threads that Trophy kept busy; load of the whole processor");
    return out;
}

static QStringList settings()
{
    cb_config c;
    char err[768] = "", text[8192];
    cb_config_defaults(&c);
    QStringList out;
    if (cb_config_load(&c, configPath().toUtf8(), 1, err, sizeof err))
        out << "THESE CANNOT BE READ: " + QString::fromUtf8(err);
    cb_config_text(&c, text, sizeof text);
    for (const QString &l : QString::fromUtf8(text).split('\n', Qt::SkipEmptyParts))
        if (!l.startsWith('#'))
            out << l;
    char dir[512];
    qstrncpy(dir, c.dir, sizeof dir);
    qint64 room = cb_disk_free(dir);
    out << (room < 0 ? QString("(the folder for clips does not exist yet, or its drive is gone)")
                     : QString("(%1 GB free there%2)").arg(double(room) / 1e9, 0, 'f', 1).arg(cb_dir_writable(dir) ? "" : "; IT CANNOT BE WRITTEN TO"));
    cb_pool games = {};
    if (!cb_pool_load(&games, CB_GAME_POOL, err, sizeof err))
        out << QString("games in the pool: %1").arg(games.n);
    cb_pool_free(&games);
    out << QString("starts at login: %1").arg(startsAtLogin() ? "yes" : "no");
    return out;
}

// Not where the clips go, now or when they were saved: that may have anything in it.
static QString withoutFolder(QString text)
{
    static const QRegularExpression setting("^dir ?= ?.*$", QRegularExpression::MultilineOption),
        saved("( saved ).*[/\\\\]([^/\\\\\n]+: [\\d.]+ MB, from )");
    text.replace(setting, "dir = (left out)").replace(saved, "\\1(folder)/\\2");
    cb_config c;
    char err[768];
    cb_config_defaults(&c);
    cb_config_load(&c, configPath().toUtf8(), 1, err, sizeof err);
    QString dir = QDir::fromNativeSeparators(QString::fromUtf8(c.dir));
    if (dir.size() > 3) // not a whole drive
        text.replace(dir, "(folder)").replace(QDir::toNativeSeparators(dir), "(folder)");
    return text;
}

// The titles are left alone: somebody may be called "what".
static void section(QStringList &out, const QString &title, const QStringList &content)
{
    QString lines = withoutNames(withoutFolder(content.join('\n')), QDir::homePath(), QFileInfo(QDir::homePath()).fileName());
    out << "" << QString(100, '=') << title << QString(100, '=') << (lines.isEmpty() ? QString("unknown") : lines);
}

// What the recorder found and chose when it was last started: drivers, libraries, encoder.
static QStringList chosen(const QStringList &diary)
{
    static const QRegularExpression wanted("^(reading frames from|PipeWire|using the GPU|recording |the screen |the desktop |video format|scaling |audio: )");
    QStringList out;
    for (const QString &l : diary)
    {
        int at = l.indexOf(" recorder: ");
        if (at < 0)
            continue;
        QString text = l.mid(at + 11);
        if (text.contains(" starts recording"))
            out.clear();
        else if (wanted.match(text).hasMatch() && !out.contains(text))
            out << text;
    }
    return out.mid(0, 40);
}

QString problemReport(const QString &window, const QString &recorder)
{
    char path[600], trial[6000], system[4000];
    cb_trial_path(path, sizeof path);
    cb_trial_report(path, trial, sizeof trial);
    cb_system_trouble(system, sizeof system);
    QString log = recorderLogPath();
    cb_diary_path(path, sizeof path, true);
    QStringList diary = lines(QString::fromUtf8(path), 40000);
    cb_diary_path(path, sizeof path, false);
    diary += lines(QString::fromUtf8(path), 40000);

    QStringList out;
    out << "TROPHY REPORT of " + QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss t");
    section(out, "THIS COMPUTER",
            QStringList("Trophy: " TROPHY_VERSION " for " + QSysInfo::buildCpuArchitecture() + ", Qt " + qVersion() +
                        (qGuiApp ? " on " + QGuiApplication::platformName() : QString())) +
                computer());
    section(out, "WHAT THE RECORDER USES, or did when it last ran", chosen(diary));
    section(out, "RIGHT NOW", QStringList("window: " + (window.isEmpty() ? "-" : window)) + (recorder.isEmpty() ? QStringList("the recorder does not answer or is not running") : recorder.split('\n')));
    QStringList wrong = QString::fromUtf8(system).split('\n', Qt::SkipEmptyParts) + whatWentWrong(diary, 100);
    section(out, "WHAT WENT WRONG", wrong.isEmpty() ? QStringList("nothing that Trophy noticed") : wrong);
    section(out, "CLIPS, in the order they were asked for and saved", clips(diary, 60));
    section(out, "MEMORY AND WORK over time", readings(diary, 200));
    section(out, "SETTINGS", settings());
    if (*trial)
        section(out, "NVIDIA WITHOUT CUDA", { QString::fromUtf8(trial).trimmed() });
    section(out, "WHAT HAPPENED, the latest last", diary.isEmpty() ? QStringList("nothing yet") : diary.mid(qMax(0, int(diary.size()) - 6000)));

    // Libraries write there on their own.
    QSet<QString> known;
    for (const QString &l : diary)
        known << l.mid(l.indexOf(": ", kStamp) + 2);
    auto others = [&known](QStringList l)
    {
        l.removeIf([&known](const QString &one)
        {
            return known.contains(one);
        });
        return l.mid(qMax(0, int(l.size()) - 200));
    };
    QStringList rest = others(lines(QFileInfo(log).path() + "/recorder-before.log", 4000));
    if (!rest.isEmpty())
        section(out, "ALSO PRINTED by the recorder before this one", rest);
    rest = others(lines(log, 4000));
    if (!rest.isEmpty())
        section(out, "ALSO PRINTED by the recorder", rest);
    return out.join('\n') + '\n';
}

QString saveReport(const QString &text, const QString &dir, QString *error)
{
    QDir().mkpath(dir);
    QFile f(dir + "/Trophy-log-" + QDateTime::currentDateTime().toString("yyyy-MM-dd-HHmmss") + ".log");
#ifdef Q_OS_WIN
    const auto how = QIODevice::WriteOnly | QIODevice::Text; // for the simplest editor
#else
    const auto how = QIODevice::WriteOnly;
#endif
    if (!f.open(how) || f.write(text.toUtf8()) < 0 || !f.flush())
    {
        *error = f.errorString();
        return {};
    }
    return f.fileName();
}
