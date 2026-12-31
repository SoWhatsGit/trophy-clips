// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/core.h"

#include <QComboBox>
#include <QDialog>
#include <QKeySequenceEdit>
#include <QList>
#include <QProcess>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QVBoxLayout;

// Looks every two seconds which applications are playing sound.
class RunningApps : public QObject
{
    Q_OBJECT
public:
    explicit RunningApps(QObject *parent);
    ~RunningApps() override;
    const QStringList &apps() const
    {
        return m_apps;
    }
signals:
    void updated(const QStringList &apps);

private:
    void look();

    QProcess m_tool;
    QTimer m_timer;
    QStringList m_apps;
};

// Pick a running application or type a name; or several, with commas between.
class AppPicker : public QComboBox
{
    Q_OBJECT
public:
    explicit AppPicker(bool several, QWidget *parent = nullptr);
    void offer(const QStringList &apps);
    void showPopup() override;

protected:
    void keyPressEvent(QKeyEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;

private:
    bool m_several;
    QString m_before; // the text when the list was opened
};

// Takes one shortcut. Qt's own goes blank at any key, even Ctrl by itself, and
// stays so if the rest never comes because another program has that shortcut.
class ShortcutEdit : public QKeySequenceEdit
{
    Q_OBJECT
public:
    explicit ShortcutEdit(const QKeySequence &keys, QWidget *parent = nullptr);
signals:
    void problem(const QString &text); // empty: none any more

protected:
    void keyPressEvent(QKeyEvent *e) override;
    void keyReleaseEvent(QKeyEvent *e) override;
    void focusOutEvent(QFocusEvent *e) override;

private:
    void showHeld();

    Qt::KeyboardModifiers m_held, m_alone; // now; and since the last other key
};

// Edits one pool. Changes are saved, and reach a running recorder, at once.
class PoolEditor : public QWidget
{
    Q_OBJECT
public:
    PoolEditor(const QString &pool, RunningApps *running, QWidget *parent = nullptr);
    ~PoolEditor() override;
signals:
    void changed();

private:
    void reload();
    void edit(const QString &app, bool add);
    void offer();

    QString m_name;
    cb_pool m_pool = {};
    QListWidget *m_list;
    RunningApps *m_running;
    AppPicker *m_new;
    QPushButton *m_remove;
    QLabel *m_hint;
};

// One of the tracks after the fixed ones.
class TrackRow : public QWidget
{
    Q_OBJECT
public:
    TrackRow(const cb_track_cfg &t, RunningApps *running, QWidget *parent = nullptr);
    void setNumber(int n);
    cb_track_cfg value() const;
signals:
    void removed(TrackRow *row);
    void poolChanged();

private:
    void sourceChanged();
    QLabel *m_number;
    QLineEdit *m_name, *m_pool;
    AppPicker *m_apps;
    QComboBox *m_source;
    QPushButton *m_edit;
};

class Updater;

// A screen's real size. Qt has only whole numbers for a screen's scale on Wayland, 2 for 125%; a window knows better.
QSize screenPixels(QSize size, double screenScale, double windowScale);

class SettingsDialog : public QDialog
{
    Q_OBJECT
public:
    // encoder, recorded: what the recorder uses now, and the size of its frames, if it runs
    explicit SettingsDialog(QWidget *parent = nullptr, const QString &encoder = QString(), Updater *updater = nullptr, QSize recorded = QSize());
    void accept() override;
signals:
    void poolChanged();

protected:
    bool event(QEvent *e) override;

private:
    QWidget *videoPage(const QString &encoder);
    QWidget *filesPage(Updater *updater);
    void explain();
    QWidget *audioPage();
    void addTrack(const cb_track_cfg &t);
    void renumber();
    void showExample();

    cb_config m_cfg;
    QSize m_recorded;
    RunningApps *m_running;
    QLabel *m_error;
    QComboBox *m_how, *m_buffer, *m_codec, *m_quality;
    QLineEdit *m_dir, *m_name;
    QComboBox *m_folders;
    QLabel *m_example, *m_plenty = nullptr;
    ShortcutEdit *m_keys;
    QCheckBox *m_login, *m_light, *m_sounds;
    QCheckBox *m_noCuda = nullptr, *m_updates = nullptr; // only on Windows, where they mean something
    QSpinBox *m_seconds, *m_fps, *m_limit, *m_memory;
    bool m_software;
    QRadioButton *m_multi, *m_single;
    QWidget *m_tracks;
    QVBoxLayout *m_rowsLayout;
    QPushButton *m_add;
    QList<TrackRow *> m_rows;
};
