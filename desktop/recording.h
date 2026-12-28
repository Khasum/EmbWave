#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace monitor {

// EWREC1 stores raw protocol payloads so replay can reuse existing validators.
enum class RecordingKind : quint8 {
    Snapshot = 1,
    FastEwf = 2,
    PointJson = 3,
    Config = 4,
    Marker = 5,
    Gap = 6,
    ConditionJson = 7
};

struct RecordingEntry {
    RecordingKind kind=RecordingKind::Marker;
    quint8 flags=0;
    quint64 sequence=0;
    quint64 deviceNs=0;
    QByteArray payload;
};

class RecordingWriter final {
public:
    RecordingWriter() = default;
    ~RecordingWriter();
    RecordingWriter(const RecordingWriter &) = delete;
    RecordingWriter &operator=(const RecordingWriter &) = delete;

    bool open(const QString &path,const QJsonObject &metadata,QString &error);
    bool append(RecordingKind kind,quint64 sequence,quint64 deviceNs,
                const QByteArray &payload,QString &error,quint8 flags=0);
    bool close(QString &error);
    void cancel();
    bool isOpen() const {return file_ != nullptr;}
    const QString &path() const {return path_;}
    quint64 records() const {return records_;}
    static quint32 crc32(QByteArrayView bytes);

private:
    class File;
    File *file_=nullptr;
    QString path_;
    quint64 records_=0;
    bool writeRecord(RecordingKind kind,quint8 flags,quint64 sequence,
                     quint64 deviceNs,const QByteArray &payload,QString &error);
};

class RecordingReader final {
public:
    bool open(const QString &path,QString &error);
    const QJsonObject &metadata() const {return metadata_;}
    const QList<RecordingEntry> &entries() const {return entries_;}
    bool sealed() const {return sealed_;}
    bool truncated() const {return truncated_;}
    bool corrupt() const {return corrupt_;}
    quint64 validRecords() const {return quint64(entries_.size());}
    int lowerBoundDeviceNs(quint64 deviceNs) const;
    QString statusText() const;

private:
    QJsonObject metadata_;
    QList<RecordingEntry> entries_;
    bool sealed_=false,truncated_=false,corrupt_=false;
};

// The producer path only copies a bounded item into memory. File I/O runs on
// a dedicated thread, so a slow disk cannot stall SSH or point-event parsing.
class RecordingQueue final {
public:
    RecordingQueue() = default;
    ~RecordingQueue();
    RecordingQueue(const RecordingQueue &) = delete;
    RecordingQueue &operator=(const RecordingQueue &) = delete;

    bool start(const QString &path,const QJsonObject &metadata,QString &error);
    bool enqueue(RecordingKind kind,quint64 sequence,quint64 deviceNs,
                 const QByteArray &payload,quint8 flags=0);
    bool stop(QString &error);
    quint64 dropped() const;
    QString failure() const;
    bool active() const;
    static constexpr qsizetype maxItems=2048;
    static constexpr qsizetype maxBytes=64*1024*1024;

private:
    struct Item {
        RecordingKind kind;
        quint8 flags;
        quint64 sequence,deviceNs;
        QByteArray payload;
    };
    void run(QString path,QJsonObject metadata);
    mutable std::mutex mutex_;
    std::condition_variable wake_,started_;
    std::deque<Item> queue_;
    qsizetype queuedBytes_=0;
    quint64 dropped_=0;
    bool stopping_=false,startedDone_=false,active_=false,failed_=false;
    QString failure_;
    std::thread worker_;
    RecordingWriter writer_;
};

// Adds stream sequencing and explicit Gap records above RecordingQueue. The
// push path only serializes short metadata and copies into the bounded queue.
// It never performs file I/O on the caller's thread.
class RecordingController final {
public:
    RecordingController() = default;
    ~RecordingController();
    RecordingController(const RecordingController &) = delete;
    RecordingController &operator=(const RecordingController &) = delete;

    bool start(const QString &path,const QJsonObject &metadata,QString &error);
    bool push(RecordingKind kind,const QByteArray &payload,quint64 deviceNs=0,quint8 flags=0);
    bool stop(QString &error);
    bool active() const;
    quint64 dropped() const;
    QString failure() const;
    QString path() const;

private:
    bool enqueueGapLocked(quint64 deviceNs);
    mutable std::mutex mutex_;
    RecordingQueue queue_;
    QString path_;
    quint64 sequence_=0;
    quint64 lastWritten_=0;
    quint64 pendingDrops_=0;
    bool active_=false;
};

} // namespace monitor
