#include "recording.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <algorithm>

namespace monitor {
namespace {
constexpr int headerSize=20;
constexpr int chunkHeaderSize=28;
constexpr int footerSize=16;
constexpr quint16 formatVersion=1;
constexpr quint32 maxMetadata=4*1024*1024;
constexpr quint32 maxPayload=64*1024*1024;
const QByteArray headerMagic("EWREC1V1",8);
const QByteArray footerMagic("EWEND1V1",8);

template<class T> void put(QByteArray &out,int offset,T value) {
    qToLittleEndian<T>(value,reinterpret_cast<uchar *>(out.data()+offset));
}

template<class T> T get(const QByteArray &bytes,int offset) {
    return qFromLittleEndian<T>(reinterpret_cast<const uchar *>(bytes.constData()+offset));
}

bool writeAll(QFile &file,const QByteArray &bytes) {
    qsizetype offset=0;
    while (offset<bytes.size()) {
        const auto written=file.write(bytes.constData()+offset,bytes.size()-offset);
        if (written<=0) return false;
        offset+=written;
    }
    return true;
}
}

class RecordingWriter::File final : public QFile {
public:
    explicit File(const QString &path):QFile(path) {}
};

RecordingWriter::~RecordingWriter() {cancel();}

quint32 RecordingWriter::crc32(QByteArrayView bytes) {
    quint32 crc=0xffffffffu;
    for (const auto byte:bytes) {
        crc^=quint32(static_cast<unsigned char>(byte));
        for (int bit=0;bit<8;++bit)
            crc=(crc&1)?(crc>>1)^0xedb88320u:crc>>1;
    }
    return ~crc;
}

bool RecordingWriter::open(const QString &path,const QJsonObject &metadata,QString &error) {
    error.clear();
    if (file_) {error="录制已经打开";return false;}
    const auto encoded=QJsonDocument(metadata).toJson(QJsonDocument::Compact);
    if (encoded.size()>int(maxMetadata)) {error="录制元数据过大";return false;}
    auto *file=new File(path);
    if (!file->open(QIODevice::WriteOnly|QIODevice::Truncate)) {
        error="无法创建录制文件 · "+file->errorString();
        delete file;
        return false;
    }
    QByteArray header(headerSize,Qt::Uninitialized);
    std::copy(headerMagic.cbegin(),headerMagic.cend(),header.begin());
    put<quint16>(header,8,formatVersion);
    put<quint16>(header,10,0);
    put<quint32>(header,12,quint32(encoded.size()));
    put<quint32>(header,16,crc32(encoded));
    if (!writeAll(*file,header) || !writeAll(*file,encoded)) {
        error="无法写入录制文件 · "+file->errorString();
        file->close();
        file->remove();
        delete file;
        return false;
    }
    file_=file;
    path_=path;
    records_=0;
    return true;
}

bool RecordingWriter::writeRecord(RecordingKind kind,quint8 flags,quint64 sequence,
                                  quint64 deviceNs,const QByteArray &payload,QString &error) {
    if (!file_) {error="录制尚未打开";return false;}
    if (payload.size()>int(maxPayload)) {error="录制块过大";return false;}
    QByteArray header(chunkHeaderSize,Qt::Uninitialized);
    header[0]=char(kind);
    header[1]=char(flags);
    put<quint16>(header,2,0);
    put<quint64>(header,4,sequence);
    put<quint64>(header,12,deviceNs);
    put<quint32>(header,20,quint32(payload.size()));
    put<quint32>(header,24,crc32(payload));
    if (!writeAll(*file_,header) || !writeAll(*file_,payload)) {
        error="录制写入失败 · "+file_->errorString();
        return false;
    }
    return true;
}

bool RecordingWriter::append(RecordingKind kind,quint64 sequence,quint64 deviceNs,
                             const QByteArray &payload,QString &error,quint8 flags) {
    if (!writeRecord(kind,flags,sequence,deviceNs,payload,error)) return false;
    ++records_;
    // Keep a readable partial file during a long manual recording. QFile is
    // intentionally used instead of QSaveFile so a process crash leaves the
    // valid prefix available to EWREC recovery.
    if ((records_&127u)==0 && !file_->flush()) {
        error="录制刷新失败 · "+file_->errorString();
        return false;
    }
    return true;
}

bool RecordingWriter::close(QString &error) {
    error.clear();
    if (!file_) return true;
    const auto path=file_->fileName();
    QByteArray footer(footerSize,Qt::Uninitialized);
    std::copy(footerMagic.cbegin(),footerMagic.cend(),footer.begin());
    put<quint64>(footer,8,records_);
    const bool written=writeAll(*file_,footer) && file_->flush();
    const auto failure=written?QString{}:file_->errorString();
    file_->close();
    if (!written) {
        QFile::remove(path);
        error="录制封存失败 · "+failure;
        delete file_;
        file_=nullptr;
        return false;
    }
    delete file_;
    file_=nullptr;
    return true;
}

void RecordingWriter::cancel() {
    if (!file_) return;
    file_->close();
    file_->remove();
    delete file_;
    file_=nullptr;
}

bool RecordingReader::open(const QString &path,QString &error) {
    metadata_={};
    entries_.clear();
    sealed_=truncated_=corrupt_=false;
    error.clear();
    QFileInfo info(path);
    if (!info.exists() || !info.isFile() || info.size()<headerSize) {
        error="录制文件不存在或头部不完整";
        return false;
    }
    constexpr qint64 maxFile=2LL*1024*1024*1024;
    if (info.size()>maxFile) {error="录制文件超过 2 GiB 上限";return false;}
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {error="无法打开录制文件 · "+file.errorString();return false;}
    const auto header=file.read(headerSize);
    if (header.size()<headerSize || header.left(8)!=headerMagic) {error="录制格式不是 EWREC1";return false;}
    if (get<quint16>(header,8)!=formatVersion) {error="不支持的录制版本";return false;}
    const auto metadataSize=get<quint32>(header,12);
    if (metadataSize>maxMetadata || file.size()-file.pos()<qint64(metadataSize)) {
        error="录制元数据长度无效";return false;
    }
    const auto metadataBytes=file.read(metadataSize);
    if (metadataBytes.size()!=qint64(metadataSize) ||
        get<quint32>(header,16)!=RecordingWriter::crc32(metadataBytes)) {
        error="录制元数据校验失败";return false;
    }
    QJsonParseError parseError;
    const auto document=QJsonDocument::fromJson(metadataBytes,&parseError);
    if (!document.isObject()) {error="录制元数据不是 JSON 对象";return false;}
    metadata_=document.object();
    while (file.pos()<file.size()) {
        const auto marker=file.read(8);
        if (marker.size()<8) {
            truncated_=true;
            error="录制尾块不完整，已恢复有效块";
            break;
        }
        if (marker==footerMagic) {
            const auto footer=file.read(footerSize-8);
            if (footer.size()!=footerSize-8) {
                truncated_=true;
                error="录制尾块不完整，已恢复有效块";
                break;
            }
            const auto count=get<quint64>(footer,0);
            if (count!=quint64(entries_.size())) {
                corrupt_=true;
                error="录制索引数量不一致，已恢复有效块";
            } else {
                sealed_=true;
            }
            if (file.pos()!=file.size()) {
                corrupt_=true;
                error="录制封存尾部有额外数据，已恢复有效块";
            }
            break;
        }
        const auto rest=file.read(chunkHeaderSize-8);
        if (rest.size()!=chunkHeaderSize-8) {
            truncated_=true;
            error="录制尾块不完整，已恢复有效块";
            break;
        }
        const auto chunkHeader=marker+rest;
        const auto payloadSize=get<quint32>(chunkHeader,20);
        if (payloadSize>maxPayload || file.size()-file.pos()<qint64(payloadSize)) {
            truncated_=true;
            error="录制尾块长度不完整，已恢复有效块";
            break;
        }
        const auto payload=file.read(payloadSize);
        if (payload.size()!=qint64(payloadSize)) {
            truncated_=true;
            error="录制尾块长度不完整，已恢复有效块";
            break;
        }
        if (get<quint32>(chunkHeader,24)!=RecordingWriter::crc32(payload)) {
            corrupt_=true;
            error="录制块校验失败，已恢复前序有效块";
            break;
        }
        const auto rawKind=static_cast<quint8>(chunkHeader.at(0));
        const bool known=rawKind>=quint8(RecordingKind::Snapshot) &&
            rawKind<=quint8(RecordingKind::ConditionJson);
        if (!known) {
            // Unknown kinds are retained for forward compatibility. Their
            // payload is still CRC checked and can be skipped by old clients.
        }
        entries_.append({static_cast<RecordingKind>(rawKind),
                         static_cast<quint8>(chunkHeader.at(1)),
                         get<quint64>(chunkHeader,4),get<quint64>(chunkHeader,12),payload});
    }
    if (file.pos()==file.size() && !sealed_ && !corrupt_ && !truncated_) {
        truncated_=true;
        error="录制未正常封存，已恢复有效块";
    }
    return true;
}

QString RecordingReader::statusText() const {
    if (corrupt_) return QStringLiteral("录制含校验错误，已恢复前序有效块");
    if (truncated_) return QStringLiteral("录制尾部不完整，已恢复前序有效块");
    if (sealed_) return QStringLiteral("录制完整封存");
    return QStringLiteral("录制状态未知");
}

int RecordingReader::lowerBoundDeviceNs(quint64 deviceNs) const {
    int low=0,high=entries_.size();
    while (low<high) {
        const int middle=low+(high-low)/2;
        if (entries_.at(middle).deviceNs<deviceNs) low=middle+1;
        else high=middle;
    }
    return low;
}

RecordingQueue::~RecordingQueue() {
    QString ignored;
    stop(ignored);
}

bool RecordingQueue::start(const QString &path,const QJsonObject &metadata,QString &error) {
    error.clear();
    std::unique_lock lock(mutex_);
    if (worker_.joinable() || active_) {
        error=QStringLiteral("录制队列已经启动");
        return false;
    }
    queue_.clear();
    queuedBytes_=0;
    dropped_=0;
    stopping_=false;
    startedDone_=false;
    active_=false;
    failed_=false;
    failure_.clear();
    worker_=std::thread(&RecordingQueue::run,this,path,metadata);
    started_.wait(lock,[this]{return startedDone_;});
    if (failed_) {
        error=failure_;
        lock.unlock();
        worker_.join();
        return false;
    }
    return true;
}

void RecordingQueue::run(QString path,QJsonObject metadata) {
    QString error;
    if (!writer_.open(path,metadata,error)) {
        std::lock_guard guard(mutex_);
        failed_=true;
        failure_=error;
        startedDone_=true;
        wake_.notify_all();
        started_.notify_all();
        return;
    }
    {
        std::lock_guard guard(mutex_);
        active_=true;
        startedDone_=true;
    }
    started_.notify_all();
    for (;;) {
        Item item{};
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock,[this]{return stopping_ || !queue_.empty();});
            if (queue_.empty() && stopping_) break;
            item=std::move(queue_.front());
            queue_.pop_front();
            queuedBytes_-=item.payload.size();
        }
        if (!writer_.append(item.kind,item.sequence,item.deviceNs,item.payload,error,item.flags)) {
            std::lock_guard guard(mutex_);
            failed_=true;
            failure_=error;
            queue_.clear();
            queuedBytes_=0;
            stopping_=true;
            break;
        }
    }
    if (failed_) {
        // Remove the incomplete file before the queue is allowed to restart,
        // otherwise the next start() sees a stale writer and reports that a
        // recording is already open.
        writer_.cancel();
    } else if (!writer_.close(error)) {
        std::lock_guard guard(mutex_);
        failed_=true;
        failure_=error;
    }
    std::lock_guard guard(mutex_);
    active_=false;
    wake_.notify_all();
}

bool RecordingQueue::enqueue(RecordingKind kind,quint64 sequence,quint64 deviceNs,
                             const QByteArray &payload,quint8 flags) {
    std::lock_guard lock(mutex_);
    if (!active_ || stopping_ || failed_ || payload.size()>maxBytes ||
        queue_.size()>=maxItems || queuedBytes_+payload.size()>maxBytes) {
        ++dropped_;
        return false;
    }
    queue_.push_back({kind,flags,sequence,deviceNs,payload});
    queuedBytes_+=payload.size();
    wake_.notify_one();
    return true;
}

bool RecordingQueue::stop(QString &error) {
    error.clear();
    {
        std::lock_guard lock(mutex_);
        if (!worker_.joinable()) {
            error=failure_;
            return !failed_;
        }
        stopping_=true;
    }
    wake_.notify_one();
    worker_.join();
    std::lock_guard lock(mutex_);
    error=failure_;
    return !failed_;
}

quint64 RecordingQueue::dropped() const {
    std::lock_guard lock(mutex_);
    return dropped_;
}

QString RecordingQueue::failure() const {
    std::lock_guard lock(mutex_);
    return failure_;
}

bool RecordingQueue::active() const {
    std::lock_guard lock(mutex_);
    return active_ && !stopping_ && !failed_;
}

RecordingController::~RecordingController() {
    QString ignored;
    stop(ignored);
}

bool RecordingController::start(const QString &path,const QJsonObject &metadata,QString &error) {
    std::lock_guard lock(mutex_);
    error.clear();
    if (active_) {
        error=QStringLiteral("录制已经启动");
        return false;
    }
    if (!queue_.start(path,metadata,error)) return false;
    path_=path;
    sequence_=lastWritten_=pendingDrops_=0;
    active_=true;
    return true;
}

bool RecordingController::enqueueGapLocked(quint64 deviceNs) {
    if (!pendingDrops_) return true;
    QJsonObject gap{{"dropped",QString::number(pendingDrops_)},
                    {"after",QString::number(lastWritten_)},
                    {"reason",QStringLiteral("bounded-recording-queue")}};
    const auto payload=QJsonDocument(gap).toJson(QJsonDocument::Compact);
    const auto sequence=++sequence_;
    if (!queue_.enqueue(RecordingKind::Gap,sequence,deviceNs,payload)) return false;
    lastWritten_=sequence;
    pendingDrops_=0;
    return true;
}

bool RecordingController::push(RecordingKind kind,const QByteArray &payload,
                               quint64 deviceNs,quint8 flags) {
    std::lock_guard lock(mutex_);
    if (!active_ || !queue_.active()) return false;
    if (!enqueueGapLocked(deviceNs)) {
        ++pendingDrops_;
        return false;
    }
    const auto sequence=++sequence_;
    if (!queue_.enqueue(kind,sequence,deviceNs,payload,flags)) {
        ++pendingDrops_;
        return false;
    }
    lastWritten_=sequence;
    return true;
}

bool RecordingController::stop(QString &error) {
    std::lock_guard lock(mutex_);
    error.clear();
    if (!active_) {
        error=queue_.failure();
        return error.isEmpty();
    }
    if (pendingDrops_) enqueueGapLocked(0);
    const bool ok=queue_.stop(error);
    if (error.isEmpty()) error=queue_.failure();
    active_=false;
    return ok && error.isEmpty();
}

bool RecordingController::active() const {
    std::lock_guard lock(mutex_);
    return active_;
}

quint64 RecordingController::dropped() const {
    std::lock_guard lock(mutex_);
    return queue_.dropped();
}

QString RecordingController::failure() const {
    std::lock_guard lock(mutex_);
    return queue_.failure();
}

QString RecordingController::path() const {
    std::lock_guard lock(mutex_);
    return path_;
}

} // namespace monitor
