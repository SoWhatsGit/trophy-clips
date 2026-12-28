// SPDX-License-Identifier: GPL-3.0-or-later
// Plays a clip with any mix of its tracks. Pictures are decoded on a thread of
// their own; the sound of all tracks is in memory, so changing the mix is instant.
#pragma once

extern "C"
{
#include "core/clip.h"
}

#include <QElapsedTimer>
#include <QIODevice>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QTimer>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

class QAudioSink;

class Mixer : public QIODevice
{
public:
    Mixer()
    {
        for (auto &v : volume)
            v = 100;
    }
    std::atomic<const cb_clip_sound *> sound{ nullptr };
    std::atomic<unsigned> tracks{ 0 };
    std::atomic<int> volume[CB_CLIP_TRACKS]; // percent
    std::atomic<qint64> at{ 0 };

protected:
    qint64 readData(char *data, qint64 max) override;
    qint64 writeData(const char *, qint64) override
    {
        return -1;
    }
    qint64 bytesAvailable() const override
    {
        return 1 << 20;
    }
    bool isSequential() const override
    {
        return true;
    }
};

class Player : public QObject
{
    Q_OBJECT
public:
    explicit Player(QObject *parent = nullptr);
    ~Player() override;
    bool open(const QString &path, QString *why);
    const cb_clip_info &info() const
    {
        return m_info;
    }
    bool playing() const
    {
        return m_playing;
    }
    double position() const;
    void play(double from, double until);
    void pause();
    void seek(double t);
    void setTracks(unsigned tracks)
    {
        m_mixer.tracks = tracks;
    }
    void setVolume(int track, int percent)
    {
        m_mixer.volume[track] = percent;
    }
    void setSize(QSize pixels); // to draw at
    void silence()
    {
        m_silent = true;
    } // for tests
signals:
    void picture(const QImage &image);
    void moved(double t);
    void stopped();
    void soundFailed(const QString &why);

private:
    void decode();
    void draw();
    void ask(double t);
    void tick();

    cb_clip *m_clip = nullptr; // the decoding thread's, once that runs
    cb_clip_info m_info = {};
    cb_clip_sound m_sound = {};
    std::thread m_decoder, m_loader;
    std::mutex m_lock;
    std::condition_variable m_wake;
    double m_wanted = -1;     // locked: seek here
    QSize m_size{ 640, 360 }; // locked
    QImage m_image;           // locked: the newest picture, until it is shown
    bool m_quit = false;      // locked
    std::atomic<bool> m_playing{ false };
    std::atomic<double> m_clock{ 0 }; // position when m_since started
    std::atomic<qint64> m_since{ 0 };
    double m_until = 0;
    qint64 m_first = 0; // sample at which the sound started
    bool m_silent = false;
    Mixer m_mixer;
    std::unique_ptr<QAudioSink> m_sink;
    QTimer m_timer;
};
