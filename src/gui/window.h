// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/link.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QSystemTrayIcon>
#include <QThread>
#include <QTimer>

class QAction;
class QCheckBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSpinBox;
class Updater;

class Window : public QMainWindow
{
    Q_OBJECT
public:
    Window();
    ~Window() override;
    void openSettings();
    void openShare();
    void startOrStop();
    QString notice() const
    {
        return m_notice;
    }
signals:
    void requestSave(int seconds, int maxMb);
    void requestStop();
    void requestReloadPools();

protected:
    void closeEvent(QCloseEvent *e) override;
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void changeEvent(QEvent *e) override;

private:
    void onStatus(const Status &s);
    bool launch();
    void recorderGone();
    void finishOld();
    void notify(const QString &text);
    void save();
    void quit();
    void reveal();
    void report();
    void readDefaults();
    void showUpdate();
    void updateNow();
    void say(const QString &text, bool file = false);
    void fit();
    QString lastError() const;

    QThread m_thread;
    Link *m_link;
    QTimer m_poll;
    Status m_status;
    bool m_known = false;   // the first status has arrived
    bool m_started = false; // we started the recorder that should be running
    QElapsedTimer m_since;  // when
    bool m_seen = false;    // and it did record
    intptr_t m_watch = -1;  // tells how it ended
    QTimer m_retry;         // runs until it is started again
    int m_tries = 0;        // how often that was tried in a row
    QString m_gone;         // what happened, until it records again
    QString m_notice;       // the same for the tray, until somebody looks at the window
    QString m_clip;         // last one saved
    int m_asked = 0;        // its size limit, in MB

    QLabel *m_state, *m_amount, *m_message, *m_old;
    QProgressBar *m_buffer, *m_progress;
    QSpinBox *m_seconds, *m_mb;
    QCheckBox *m_limit;
    QPushButton *m_save, *m_toggle, *m_show, *m_share;
    Updater *m_updater = nullptr; // only on Windows, if Trophy was installed
    QWidget *m_updateRow;
    QLabel *m_updateText;
    QPushButton *m_updateNow;
    QSystemTrayIcon m_tray;
    QAction *m_traySave, *m_trayToggle;
};
