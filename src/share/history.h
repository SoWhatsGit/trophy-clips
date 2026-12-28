// SPDX-License-Identifier: GPL-3.0-or-later
// What was shared: which part of which clip, and where its link leads until
// when. The copies themselves are temporary; this is enough to make them again.
#pragma once

#include <QList>
#include <QString>

struct Shared
{
    QString clip;              // fingerprint(), so that it survives renaming and moving
    QString name;              // of the file, for people who look into the list
    qint64 start = 0, end = 0; // milliseconds
    unsigned tracks = 0;
    QList<int> volume; // percent, for each track; empty: all as recorded
    QString host, link;
    qint64 sent = 0, expires = 0; // seconds since 1970; expires 0: no date

    bool samePart(const Shared &o) const
    {
        return clip == o.clip && start == o.start && end == o.end && tracks == o.tracks &&
               volume == o.volume;
    }
    QString key() const; // names a copy of this part
    bool online() const; // as far as the host's promise goes
};

class History
{
public:
    static QString fingerprint(const QString &path); // empty if it cannot be read
    void load();
    // Both return nullptr if there is none, and are valid until the next change.
    const Shared *find(const Shared &like) const; // the same part
    const Shared *latest(const QString &clip) const;
    void remember(const Shared &s);

private:
    static QString path();
    QList<Shared> m_list; // oldest first
};
