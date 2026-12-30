// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/update.h"
#include "gui/core.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QVersionNumber>

#define NOMINMAX
#include <windows.h>
// after windows.h
#include <bcrypt.h>
#include <shellapi.h>

static const char kUrl[] = "https://api.github.com/repos/SoWhatsGit/trophy-clips/releases/latest";
static const qint64 kDay = 24 * 3600 * 1000LL, kHour = 3600 * 1000LL;
static const qint64 kLargest = 500 << 20;

QByteArray updateKey()
{
    return QByteArray::fromHex("b4956d021220754fba6aa823141fea8bcacf5156cf1decad1b296fd77442eab3"
                               "7421f232223d769cdac1f8135472247f4dbda1586d03919c8cbe099983825cfd");
}

// ---- what a release is

static QString setupName(const QString &version)
{
    return "trophy-clips-setup-" + version + ".exe";
}

// Three numbers, as in every version of Trophy: it becomes part of file names.
static bool isVersion(const QString &s)
{
    qsizetype end = 0;
    const QVersionNumber v = QVersionNumber::fromString(s, &end);
    return v.segmentCount() == 3 && end == s.size() && v.toString() == s;
}

bool newerVersion(const QString &a, const QString &than)
{
    return isVersion(a) && QVersionNumber::fromString(a) > QVersionNumber::fromString(than);
}

Release releaseFrom(const QByteArray &json)
{
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    const QString tag = o["tag_name"].toString(), version = tag.mid(1);
    if (!tag.startsWith('v') || !isVersion(version) || o["draft"].toBool() || o["prerelease"].toBool())
        return {};
    Release r{ version, {}, {} };
    for (const QJsonValue &v : o["assets"].toArray())
    {
        const QString name = v["name"].toString();
        const QUrl url(v["browser_download_url"].toString(), QUrl::StrictMode);
        if (name == setupName(version))
            r.setup = url;
        else if (name == setupName(version) + ".sig")
            r.note = url;
    }
    return r.setup.isValid() && r.note.isValid() ? r : Release();
}

// ECDSA with P-256; both the key and the signature are two numbers of 32 bytes.
static bool isSigned(const QByteArray &text, const QByteArray &signature, const QByteArray &key)
{
    if (key.size() != 64 || signature.size() != 64)
        return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE k = nullptr;
    BCRYPT_ECCKEY_BLOB head = { BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32 };
    QByteArray blob(reinterpret_cast<const char *>(&head), sizeof head);
    blob += key;
    QByteArray hash = QCryptographicHash::hash(text, QCryptographicHash::Sha256), sig = signature;
    auto bytes = [](QByteArray &b)
    {
        return reinterpret_cast<PUCHAR>(b.data());
    };
    const bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) >= 0 &&
                    BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &k, bytes(blob), ULONG(blob.size()), 0) >= 0 &&
                    BCryptVerifySignature(k, nullptr, bytes(hash), ULONG(hash.size()), bytes(sig), ULONG(sig.size()), 0) == 0;
    if (k)
        BCryptDestroyKey(k);
    if (alg)
        BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

// "trophy-clips 0.2.1 67295792 25ff8a...", and the signature of that line on the next one
Note noteFrom(const QByteArray &text, const QByteArray &key)
{
    const QList<QByteArray> lines = QByteArray(text).replace("\r", "").split('\n');
    if (lines.size() < 2 || !isSigned(lines[0], QByteArray::fromBase64(lines[1]), key))
        return {};
    const QList<QByteArray> word = lines[0].split(' ');
    if (word.size() != 4 || word[0] != "trophy-clips" || !isVersion(QString::fromLatin1(word[1])))
        return {};
    Note n{ QString::fromLatin1(word[1]), word[2].toLongLong(), QByteArray::fromHex(word[3]) };
    return n.size > 0 && n.size < kLargest && n.sha256.size() == 32 ? n : Note();
}

// ---- where things are

static QString folder()
{
    return QFileInfo(recorderLogPath()).path() + "/update";
}
// Which version was tried last, by itself or not: once is enough, and afterwards it tells that it worked.
static QString triedPath()
{
    return folder() + "/tried";
}

static QString tried()
{
    QFile f(triedPath());
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.read(40)).trimmed() : QString();
}

static bool beside(const char *name)
{
    return QFileInfo::exists(QCoreApplication::applicationDirPath() + '/' + name);
}

bool Updater::possible()
{
    return beside("uninstall.exe") || qEnvironmentVariableIsSet("TROPHY_UPDATE_URL");
}

QString Updater::updated()
{
    if (tried() != TROPHY_VERSION)
        return {};
    QDir(folder()).removeRecursively();
    return TROPHY_VERSION;
}

static bool somebodyPlays()
{
    QUERY_USER_NOTIFICATION_STATE s;
    return SHQueryUserNotificationState(&s) == S_OK &&
           (s == QUNS_BUSY || s == QUNS_RUNNING_D3D_FULL_SCREEN || s == QUNS_PRESENTATION_MODE);
}
bool (*Updater::busy)() = somebodyPlays;

static bool automatic()
{
    cb_config c;
    char err[768];
    cb_config_defaults(&c);
    cb_config_load(&c, configPath().toUtf8(), 1, err, sizeof err);
    return c.updates;
}

// ---- looking and fetching

Updater::Updater(QObject *parent, const QByteArray &key) : QObject(parent), m_key(key)
{
    findReady();
    m_wait = 60000; // not while everything else starts
    m_asked.start();
    connect(&m_timer, &QTimer::timeout, this, &Updater::tick);
    m_timer.start(30000);
}

Updater::~Updater()
{
    drop();
}

void Updater::say(const QString &text)
{
    m_said = text;
    emit changed();
}

// What was fetched before, checked again: this folder is the user's, and anything may write there.
void Updater::findReady()
{
    m_ready.clear();
    for (const QString &name : QDir(folder()).entryList({ "*.exe.sig" }, QDir::Files))
    {
        QFile f(folder() + '/' + name);
        const Note n = f.open(QIODevice::ReadOnly) ? noteFrom(f.read(4096), m_key) : Note();
        f.close();
        QFile setup(folder() + '/' + setupName(n.version));
        QCryptographicHash h(QCryptographicHash::Sha256);
        if (!n.version.isEmpty() && newerVersion(n.version, TROPHY_VERSION) && (m_ready.isEmpty() || newerVersion(n.version, m_ready)) &&
            setup.size() == n.size && setup.open(QIODevice::ReadOnly) && h.addData(&setup) && h.result() == n.sha256)
            m_ready = n.version;
    }
    // The rest is damaged, too old, or an installer that has done its work.
    if (!m_file.isOpen())
        for (const QString &name : QDir(folder()).entryList({ "trophy-clips-setup-*" }, QDir::Files))
            if (m_ready.isEmpty() || (name != setupName(m_ready) && name != setupName(m_ready) + ".sig"))
                QFile::remove(folder() + '/' + name);
}

void Updater::setPlaying(bool on)
{
    m_playing = on;
}

void Updater::tick()
{
    if (m_reply)
    {
        if (!m_byHand && (m_playing || busy()))
        {
            LOGN("a game is in front; the update waits");
            drop();
        }
        return;
    }
    if (m_asked.elapsed() < m_wait || m_playing || busy() || !automatic())
        return;
    ask();
}

void Updater::look()
{
    m_byHand = true;
    if (!m_reply)
        ask();
    say(tr("Looking for a new version…"));
}

QNetworkReply *Updater::get(const QUrl &url)
{
    QNetworkRequest r(url);
    r.setHeader(QNetworkRequest::UserAgentHeader, "trophy-clips/" TROPHY_VERSION);
    r.setTransferTimeout(30000); // without any progress
    return m_net.get(r);
}

void Updater::drop()
{
    if (m_reply)
    {
        QNetworkReply *r = m_reply;
        m_reply = nullptr;
        r->disconnect(this);
        r->abort();
        r->deleteLater();
    }
    if (m_file.isOpen())
        m_file.remove();
}

void Updater::fail(const QString &what, const QString &why)
{
    LOGN("no update: %s (%s)", what.toUtf8().constData(), why.toUtf8().constData());
    drop();
    m_wait = kHour;
    m_asked.start();
    m_byHand = false;
    say(what);
}

void Updater::ask()
{
    m_asked.start();
    m_wait = kDay;
    const QByteArray other = qgetenv("TROPHY_UPDATE_URL"); // for tests; what it leads to has to be signed all the same
    m_reply = get(QUrl(other.isEmpty() ? QString::fromLatin1(kUrl) : QString::fromUtf8(other)));
    connect(m_reply, &QNetworkReply::finished, this, [this, own = other.isEmpty()]
    {
        const int code = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (m_reply->error() != QNetworkReply::NoError)
            return fail(tr("GitHub could not be asked for a new version."), code ? QString("code %1").arg(code) : m_reply->errorString());
        m_release = releaseFrom(m_reply->read(4 << 20));
        drop();
        if (m_release.version.isEmpty() || !newerVersion(m_release.version, TROPHY_VERSION))
        {
            LOGN("looked for an update: %s is the newest for this computer", TROPHY_VERSION);
            m_byHand = false;
            return say(tr("You have the newest version, %1.").arg(TROPHY_VERSION));
        }
        if (m_ready == m_release.version)
        {
            m_byHand = false;
            return say(tr("Version %1 is ready to be installed.").arg(m_ready));
        }
        if (own && (m_release.setup.scheme() != "https" || m_release.note.scheme() != "https"))
            return fail(tr("GitHub gave a strange answer."), "not https");
        LOGN("there is an update: %s", m_release.version.toUtf8().constData());
        fetchNote();
    });
}

void Updater::fetchNote()
{
    m_reply = get(m_release.note);
    connect(m_reply, &QNetworkReply::finished, this, [this]
    {
        if (m_reply->error() != QNetworkReply::NoError)
            return fail(tr("Version %1 could not be downloaded.").arg(m_release.version), m_reply->errorString());
        m_noteText = m_reply->read(4096);
        drop();
        m_note = noteFrom(m_noteText, m_key);
        if (m_note.version != m_release.version)
            return fail(tr("Version %1 is not signed by Trophy's makers, so it is not installed.").arg(m_release.version), "bad signature");
        fetchSetup();
    });
}

void Updater::fetchSetup()
{
    QDir().mkpath(folder());
    m_file.setFileName(folder() + '/' + setupName(m_note.version) + ".part");
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return fail(tr("Version %1 could not be downloaded.").arg(m_note.version), m_file.errorString());
    say(tr("Version %1 is being downloaded…").arg(m_note.version));
    m_got = 0;
    m_hash.reset();
    m_reply = get(m_release.setup);
    m_reply->setReadBufferSize(4 << 20);
    auto take = [this]
    {
        const QByteArray data = m_reply->readAll();
        m_got += data.size();
        m_hash.addData(data);
        if (m_got <= m_note.size && m_file.write(data) == data.size())
            return true;
        fail(tr("Version %1 could not be downloaded.").arg(m_note.version), m_got > m_note.size ? QString("too large") : m_file.errorString());
        return false;
    };
    connect(m_reply, &QNetworkReply::readyRead, this, take);
    connect(m_reply, &QNetworkReply::finished, this, [this, take]
    {
        if (m_reply->error() != QNetworkReply::NoError)
            return fail(tr("Version %1 could not be downloaded.").arg(m_note.version), m_reply->errorString());
        if (take())
            finishSetup();
    });
}

void Updater::finishSetup()
{
    const QString path = folder() + '/' + setupName(m_note.version);
    if (m_got != m_note.size || m_hash.result() != m_note.sha256 || !m_file.flush())
        return fail(tr("Version %1 arrived damaged.").arg(m_note.version), QString("%1 of %2 bytes").arg(m_got).arg(m_note.size));
    m_file.close();
    m_reply->deleteLater();
    m_reply = nullptr;
    m_byHand = false;
    QFile::remove(path);
    QFile sig(path + ".sig");
    if (!m_file.rename(path) || !sig.open(QIODevice::WriteOnly) || sig.write(m_noteText) != m_noteText.size() || !sig.flush())
        return fail(tr("Version %1 could not be downloaded.").arg(m_note.version), sig.errorString());
    sig.close();
    m_ready = m_note.version;
    LOGN("update %s is here and checked", m_ready.toUtf8().constData());
    say(tr("Version %1 is ready to be installed.").arg(m_ready));
}

// ---- installing

static bool atWork()
{
    char reply[2048];
    return cb_ipc_request("status", reply, sizeof reply) >= 0 || cb_ipc_request_finisher("status", reply, sizeof reply) >= 0;
}

bool Updater::install(bool background, QString *why)
{
    findReady(); // once more, right before it runs
    if (m_ready.isEmpty())
        return *why = tr("The downloaded update is gone or damaged."), false;
    if (atWork())
        return *why = tr("Trophy is recording or finishing clips."), false;
    // Windows does not let anybody write to a program that runs.
    QFile share(QCoreApplication::applicationDirPath() + "/trophy-clips-share.exe");
    if (share.exists() && cb_dir_writable(QCoreApplication::applicationDirPath().toUtf8()) && !share.open(QIODevice::ReadWrite))
        return *why = tr("\"Trim and share\" is open."), false;
    share.close();
    QFile f(triedPath());
    if (!f.open(QIODevice::WriteOnly) || f.write(m_ready.toLatin1()) < 0 || !f.flush())
        return *why = f.errorString(), false;
    f.close();
    LOGN("installing the update %s", m_ready.toUtf8().constData());
    const QString setup = QDir::toNativeSeparators(folder() + '/' + setupName(m_ready));
    if (!QProcess::startDetached(setup, { "/S", background ? "/start=tray" : "/start=window" }))
        return *why = tr("The installer could not be started."), false;
    return true;
}

bool Updater::installAtStart(bool background)
{
    QString why;
    // Installed for everyone, Windows asks for an administrator: nobody wants that out of the blue.
    if (m_ready.isEmpty() || !possible() || !automatic() || tried() == m_ready ||
        !cb_dir_writable(QCoreApplication::applicationDirPath().toUtf8()))
        return false;
    if (install(background, &why))
        return true;
    LOGN("the update has to wait: %s", why.toUtf8().constData());
    return false;
}
