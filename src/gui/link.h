// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QString>

struct Status
{
    bool running = false;   // a recorder exists
    bool recording = false; // and has a picture
    bool playing = false;   // a game is in front
    double buffered = 0, megabytes = 0;
    int seconds = 0, width = 0, height = 0;
    QString encoder, shortcut;
    QString trouble; // what keeps a clip from being written
    QString other;   // another program that records or streams the screen
    // Clips from a recording that has ended, which a program without a window goes on with.
    int left = 0, percent = 0, failed = 0;
    bool finished = false; // all of them, just now
    QString all;           // everything the recorder told, for a report
};
Q_DECLARE_METATYPE(Status)

// Talks to the recorder. Lives on its own thread: the recorder does not answer
// while the desktop's screen picker is open.
class Link : public QObject
{
    Q_OBJECT
public slots:
    void poll();
    void save(int seconds, int maxMb); // maxMb -1: no limit
    void stop();
    void reloadPools();
signals:
    void status(const Status &s);
    void saveProgress(int percent);
    void saveDone(const QString &path);
    void saveFailed(const QString &why);

private:
    int m_job = 0;
};
