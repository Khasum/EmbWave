#pragma once

#include "recording.h"
#include <QList>
#include <QString>

namespace monitor {

// Sequence-order cursor over an EWREC1 file. Device-time seeking uses a
// separate sorted index and leaves zero-time control or Gap records intact.
class ReplaySource final {
public:
    bool open(const QString &path,QString &error);
    void close();
    bool isOpen() const { return open_; }
    const QJsonObject &metadata() const { return reader_.metadata(); }
    const QList<RecordingEntry> &entries() const { return reader_.entries(); }
    QString statusText() const { return reader_.statusText(); }
    bool sealed() const { return reader_.sealed(); }
    bool truncated() const { return reader_.truncated(); }
    bool corrupt() const { return reader_.corrupt(); }

    int size() const { return entries().size(); }
    int position() const { return cursor_; }
    const RecordingEntry *current() const;
    void reset() { cursor_=-1; }
    bool next(RecordingEntry &out);
    bool previous(RecordingEntry &out);
    bool seekIndex(int index);
    bool seekDeviceNs(quint64 deviceNs);
    int timedEntryCount() const { return timeOrder_.size(); }
    static QString kindName(RecordingKind kind);

private:
    RecordingReader reader_;
    QList<int> timeOrder_;
    int cursor_=-1;
    bool open_=false;
};

} // namespace monitor
