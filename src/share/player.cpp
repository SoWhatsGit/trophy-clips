// SPDX-License-Identifier: GPL-3.0-or-later
#include "share/player.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QMediaDevices>

#include <algorithm>
#include <chrono>
#include <cmath>

using namespace std::chrono_literals;

static qint64 now()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

qint64 Mixer::readData(char *data, qint64 max)
{
    int frames = int(qMin<qint64>(max / 4, 1 << 16));
    qint64 from = at.fetch_add(frames);
    int percent[CB_CLIP_TRACKS];
    std::copy(std::begin(volume), std::end(volume), percent);
    if (const cb_clip_sound *s = sound)
        cb_clip_sound_mix(s, tracks, percent, from, reinterpret_cast<int16_t *>(data), frames);
    else
        memset(data, 0, size_t(frames) * 4);
    return frames * 4;
}

Player::Player(QObject *parent) : QObject(parent)
{
    m_mixer.open(QIODevice::ReadOnly);
    m_timer.setInterval(15);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &Player::tick);
}

Player::~Player()
{
    m_sink.reset();
    {
        std::lock_guard<std::mutex> l(m_lock);
        m_quit = true;
    }
    m_wake.notify_all();
    if (m_decoder.joinable())
        m_decoder.join();
    if (m_loader.joinable())
        m_loader.join();
    cb_clip_sound_free(&m_sound);
    cb_clip_close(&m_clip);
}

bool Player::open(const QString &path, QString *why)
{
    char err[768] = "";
    QByteArray p = path.toUtf8();
    m_clip = cb_clip_open(p, err, sizeof err);
    if (!m_clip)
    {
        *why = QString::fromUtf8(err);
        return false;
    }
    m_info = *cb_clip_get_info(m_clip);
    m_decoder = std::thread(&Player::decode, this);
    if (m_info.n_tracks && !m_silent) // the first time takes a while: not when Play is pressed
        QTimer::singleShot(0, this, []
        {
            QMediaDevices::defaultAudioOutput();
        });
    if (m_info.n_tracks)
        m_loader = std::thread([this, p]
        {
            char err[768] = "";
            if (!cb_clip_sound_load(&m_sound, p, err, sizeof err))
                m_mixer.sound = &m_sound;
            else
                emit soundFailed(QString::fromUtf8(err));
        });
    seek(0);
    return true;
}

double Player::position() const
{
    return m_playing ? m_clock + (now() - m_since) / 1e6 : double(m_clock);
}

void Player::ask(double t)
{
    {
        std::lock_guard<std::mutex> l(m_lock);
        m_wanted = t;
    }
    m_wake.notify_all();
}

void Player::setSize(QSize pixels)
{
    {
        std::lock_guard<std::mutex> l(m_lock);
        if (pixels == m_size || pixels.isEmpty())
            return;
        m_size = pixels;
    }
    if (m_clip && !m_playing)
        ask(m_clock);
}

void Player::play(double from, double until)
{
    pause();
    m_until = until;
    m_clock = from;
    ask(from);
    if (!m_silent && m_info.n_tracks)
    {
        QAudioFormat f;
        f.setSampleRate(CB_CLIP_RATE);
        f.setChannelCount(2);
        f.setSampleFormat(QAudioFormat::Int16);
        QAudioDevice out = QMediaDevices::defaultAudioOutput();
        if (!out.isNull())
        {
            m_sink = std::make_unique<QAudioSink>(out, f);
            m_first = llrint(from * CB_CLIP_RATE);
            m_mixer.at = m_first;
            m_sink->setBufferSize(CB_CLIP_RATE / 10 * 4);
            m_sink->start(&m_mixer);
        }
    }
    m_since = now();
    {
        std::lock_guard<std::mutex> l(m_lock);
        m_playing = true;
    }
    m_wake.notify_all();
    m_timer.start();
}

void Player::pause()
{
    if (!m_playing)
        return;
    m_clock = position();
    m_playing = false;
    m_timer.stop();
    m_sink.reset();
}

void Player::seek(double t)
{
    pause();
    m_clock = t;
    ask(t);
    emit moved(t);
}

void Player::tick()
{
    // Follow the sound card; its reports are too coarse to be the clock itself.
    if (m_sink && m_sink->state() == QAudio::ActiveState)
    {
        double heard = double(m_first) / CB_CLIP_RATE + m_sink->processedUSecs() / 1e6;
        double off = heard - position();
        if (m_sink->processedUSecs() > 0 && std::abs(off) > .04)
            m_clock = m_clock + off;
    }
    double t = position();
    if (t < m_until)
    {
        emit moved(t);
        return;
    }
    pause();
    m_clock = m_until;
    emit moved(m_until);
    emit stopped();
}

// ---- the decoding thread

void Player::draw()
{
    QSize size;
    {
        std::lock_guard<std::mutex> l(m_lock);
        size = m_size;
    }
    QImage img(size, QImage::Format_RGB32);
    if (cb_clip_draw(m_clip, img.bits(), size.width(), size.height(), int(img.bytesPerLine())) < 0)
        return;
    bool idle;
    {
        std::lock_guard<std::mutex> l(m_lock);
        idle = m_image.isNull(); // otherwise the window is on its way to fetch it
        m_image = img;
    }
    if (idle)
        QMetaObject::invokeMethod(this, [this]
        {
            QImage i;
            {
                std::lock_guard<std::mutex> l(m_lock);
                i.swap(m_image);
            }
            emit picture(i);
        }, Qt::QueuedConnection);
}

void Player::decode()
{
    const double frame = 1 / m_info.fps;
    double at = -1; // time of the last decoded picture; -1: none
    bool end = false;
    qint64 drawn = 0;
    std::unique_lock<std::mutex> l(m_lock);
    for (;;)
    {
        m_wake.wait(l, [&]
        {
            return m_quit || m_wanted >= 0 || (m_playing && !end);
        });
        if (m_quit)
            return;
        double t;
        if (m_wanted >= 0)
        {
            double to = m_wanted;
            m_wanted = -1;
            l.unlock();
            // Going on from here beats going back to a keyframe, if it is near.
            if (at < 0 || end || to < at - frame / 2 || to > at + 1)
            {
                cb_clip_seek(m_clip, to);
                at = -1;
                end = false;
            }
            bool newer = false;
            while (at < to - frame / 2 && !newer)
            {
                if (cb_clip_next(m_clip, &t) <= 0)
                {
                    end = true;
                    break;
                }
                at = t;
                l.lock();
                newer = m_wanted >= 0 || m_quit;
                l.unlock();
            }
            // While somebody drags along the timeline, show how far we got.
            if (at >= 0 && (!newer || now() - drawn > 60000))
            {
                draw();
                drawn = now();
            }
            l.lock();
            continue;
        }
        l.unlock();
        if (cb_clip_next(m_clip, &t) <= 0)
        {
            end = true;
            l.lock();
            continue;
        }
        at = t;
        l.lock();
        double wait;
        while (!m_quit && m_wanted < 0 && m_playing && (wait = t - position()) > 0)
            m_wake.wait_for(l, std::chrono::duration<double>(qMin(wait, .02)));
        if (m_quit || m_wanted >= 0 || !m_playing)
            continue;
        bool late = position() - t > .1;
        l.unlock();
        if (!late || now() - drawn > 250000)
        {
            draw();
            drawn = now();
        }
        l.lock();
    }
}
