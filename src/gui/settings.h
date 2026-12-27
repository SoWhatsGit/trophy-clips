// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/core.h"

#include <QDialog>
#include <QList>
#include <QProcess>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QKeySequenceEdit;
class QLineEdit;
class QListWidget;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QVBoxLayout;

// Edits one pool. Changes are saved, and reach a running recorder, at once.
class PoolEditor : public QWidget {
    Q_OBJECT
public:
    explicit PoolEditor(const QString &pool, QWidget *parent = nullptr);
    ~PoolEditor() override;
signals:
    void changed();

private:
    void reload();
    void edit(const QString &app, bool add);
    void refreshApps();

    QString m_name;
    cb_pool m_pool = {};
    QListWidget *m_list;
    QComboBox *m_new;
    QPushButton *m_remove;
    QLabel *m_hint;
    QProcess m_apps;
    QTimer m_timer;
};

// One of the tracks after the fixed ones.
class TrackRow : public QWidget {
    Q_OBJECT
public:
    explicit TrackRow(const cb_track_cfg &t, QWidget *parent = nullptr);
    void setNumber(int n);
    cb_track_cfg value() const;
signals:
    void removed(TrackRow *row);
    void poolChanged();

private:
    void sourceChanged();
    QLabel *m_number;
    QLineEdit *m_name, *m_match;
    QComboBox *m_source;
    QPushButton *m_edit;
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(QWidget *parent = nullptr);
    void accept() override;
signals:
    void poolChanged();

private:
    QWidget *videoPage();
    QWidget *audioPage();
    void addTrack(const cb_track_cfg &t);
    void renumber();

    cb_config m_cfg;
    QLabel *m_error;
    QComboBox *m_how, *m_codec, *m_quality, *m_effort;
    QLineEdit *m_dir;
    QKeySequenceEdit *m_keys;
    QCheckBox *m_login;
    QSpinBox *m_seconds, *m_fps, *m_limit, *m_passes;
    QRadioButton *m_multi, *m_single;
    QWidget *m_tracks;
    QVBoxLayout *m_rowsLayout;
    QPushButton *m_add;
    QList<TrackRow *> m_rows;
};
