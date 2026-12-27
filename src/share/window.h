// SPDX-License-Identifier: GPL-3.0-or-later
// Trim a clip, pick the tracks to hear, and get a link or a file.
#pragma once

#include "share/player.h"
#include "share/upload.h"

#include <QList>
#include <QTemporaryDir>
#include <QWidget>

#include <memory>

class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class Timeline;

class View : public QWidget { // the picture, as large as fits
    Q_OBJECT
public:
    explicit View(QWidget *parent = nullptr);
    void setImage(const QImage &i);
    void setShape(int width, int height);
signals:
    void sized(QSize pixels);
    void clicked();

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override { report(); }
    void mousePressEvent(QMouseEvent *) override { emit clicked(); }

private:
    QSize fitted() const;
    void report();
    QImage m_image;
    QSize m_shape{16, 9};
};

class ShareWindow : public QWidget {
    Q_OBJECT
public:
    ShareWindow();
    ~ShareWindow() override;
    bool open(const QString &path);
    void choose();
    void silence() { m_silent = true; } // for tests
signals:
    void cutProgress(int percent);
    void cutDone(const QString &path, const QString &error);

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    void playOrPause();
    void trackClicked(int i);
    unsigned tracks() const;
    void updateTimes();
    void step(int frames);
    void cut(const QString &to, qint64 maxBytes);
    void share();
    void saveAs();
    void send(const QString &file);
    void setBusy(bool busy, const QString &what = QString());
    void say(const QString &text);

    std::unique_ptr<Player> m_player;
    Upload m_upload;
    std::thread m_cutter;
    std::atomic<bool> m_cancel{false};
    QTemporaryDir m_dir;
    QString m_file;
    QString m_ready, m_readyKey, m_key; // a finished copy, in case sending it fails
    bool m_sharing = false, m_busy = false, m_silent = false;

    View *m_view;
    Timeline *m_line;
    QPushButton *m_play, *m_share, *m_save, *m_stop, *m_copy;
    QLabel *m_times, *m_message;
    QHBoxLayout *m_trackRow;
    QList<QCheckBox *> m_tracks;
    QComboBox *m_host;
    QProgressBar *m_progress;
    QLineEdit *m_link;
};
