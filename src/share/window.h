// SPDX-License-Identifier: GPL-3.0-or-later
// Trim a clip, pick the tracks to hear, and get a link or a file.
#pragma once

#include "gui/copies.h"
#include "share/history.h"
#include "share/player.h"
#include "share/upload.h"

#include <QList>
#include <QWidget>

#include <memory>

class QCheckBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSlider;
class Timeline;

class View : public QWidget
{ // the picture, as large as fits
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
    void resizeEvent(QResizeEvent *) override
    {
        report();
    }
    void mousePressEvent(QMouseEvent *) override
    {
        emit clicked();
    }

private:
    QSize fitted() const;
    void report();
    QImage m_image;
    QSize m_shape{ 16, 9 };
};

class ShareWindow : public QWidget
{
    Q_OBJECT
public:
    ShareWindow();
    ~ShareWindow() override;
    bool open(const QString &path);
    void choose();
    void silence()
    {
        m_silent = true;
    } // for tests
signals:
    void cutProgress(int percent);
    void cutDone(const QString &path, const QString &error);

protected:
    void closeEvent(QCloseEvent *e) override;
    void changeEvent(QEvent *e) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *e) override;

private:
    void playOrPause();
    void trackClicked(int i);
    unsigned tracks() const;
    void showVolume(int i);
    void updateTimes();
    void step(int frames);
    void cut(const Shared &part, const QString &to, qint64 maxBytes);
    void share(bool plain);
    void upload(); // cut first, unless that is done
    void saveAs();
    void send(const QString &file);
    Shared selection() const;
    void showLink(const Shared &s, const QString &text);
    void updateButton();
    void partChanged(); // by the user: another part, other tracks or volumes
    void take(bool plain);
    QString forDiscord(const QString &link) const;
    void copy(const QString &link);
    void setBusy(bool busy, const QString &what = QString());
    void say(const QString &text);

    std::unique_ptr<Player> m_player;
    Upload m_upload;
    std::thread m_cutter;
    std::atomic<bool> m_cancel{ false };
    Copies m_copies;
    QString m_file;
    qint64 m_bytes = 0; // its size
    QString m_print;    // the clip's fingerprint
    History m_history;
    Shared m_now;         // what is being shared; the controls may change meanwhile
    Shared m_shown;       // whose link is shown
    QString m_plain;      // that link, without the page for Discord
    bool m_works = false; // it was looked at in this window
    bool m_wantPlain = false;
    QString m_uncopied; // a link the clipboard may have refused
    bool m_sharing = false, m_busy = false, m_silent = false;

    View *m_view;
    Timeline *m_line;
    QPushButton *m_play, *m_share, *m_save, *m_stop, *m_copy, *m_copyPlain, *m_other;
    QLabel *m_times, *m_message;
    QGridLayout *m_trackGrid;
    QList<QCheckBox *> m_tracks;
    QList<QSlider *> m_volumes;
    QProgressBar *m_progress;
    QLineEdit *m_link;
};
