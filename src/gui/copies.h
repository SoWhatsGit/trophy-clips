// SPDX-License-Identifier: GPL-3.0-or-later
// The temporary folder for the copies that are shared. They stay as long as any
// part of Trophy with a window or a tray icon runs, so that sharing something
// again takes no time. The last one to leave clears the folder; if that never
// happened, the next one to come does.
#pragma once

#include <QLockFile>
#include <QString>

#include <memory>

class Copies
{
public:
    Copies();
    ~Copies();
    Copies(const Copies &) = delete;
    Copies &operator=(const Copies &) = delete;

    static QString folder();                 // the user's own
    static QString file(const QString &key); // where the finished copy is or would be
    QString draft(const QString &key) const; // to write it to; nobody else uses that
    // Moves a draft to its place, and removes the oldest if there are many.
    QString finish(const QString &draft, const QString &key) const;

private:
    static bool inUse();
    static void clear();
    QString m_id;
    std::unique_ptr<QLockFile> m_lock;
};
