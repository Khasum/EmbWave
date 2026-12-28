#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QtGlobal>

namespace monitor {

// EWREC1 stores raw protocol payloads so replay can reuse existing validators.
enum class RecordingKind : quint8 {
    Snapshot = 1,
    FastEwf = 2,
    PointJson = 3,
    Config = 4,
    Marker = 5,
    Gap = 6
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

} // namespace monitor
