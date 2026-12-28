#include "replay_source.h"

#include <algorithm>

namespace monitor {

bool ReplaySource::open(const QString &path,QString &error) {
    close();
    if (!reader_.open(path,error)) return false;
    timeOrder_.reserve(reader_.entries().size());
    for (int i=0;i<reader_.entries().size();++i)
        if (reader_.entries().at(i).deviceNs) timeOrder_.append(i);
    std::sort(timeOrder_.begin(),timeOrder_.end(),[this](int left,int right) {
        const auto &a=reader_.entries().at(left),&b=reader_.entries().at(right);
        if (a.deviceNs!=b.deviceNs) return a.deviceNs<b.deviceNs;
        return a.sequence<b.sequence;
    });
    open_=true;
    return true;
}

void ReplaySource::close() {
    reader_=RecordingReader{};
    timeOrder_.clear();
    cursor_=-1;
    open_=false;
}

const RecordingEntry *ReplaySource::current() const {
    if (cursor_<0 || cursor_>=entries().size()) return nullptr;
    return &entries().at(cursor_);
}

bool ReplaySource::next(RecordingEntry &out) {
    if (!open_ || cursor_+1>=entries().size()) return false;
    ++cursor_;
    out=entries().at(cursor_);
    return true;
}

bool ReplaySource::previous(RecordingEntry &out) {
    if (!open_ || cursor_<=0) return false;
    --cursor_;
    out=entries().at(cursor_);
    return true;
}

bool ReplaySource::seekIndex(int index) {
    if (!open_ || index<0 || index>=entries().size()) return false;
    cursor_=index;
    return true;
}

bool ReplaySource::seekDeviceNs(quint64 deviceNs) {
    if (!open_ || timeOrder_.isEmpty()) return false;
    const auto it=std::lower_bound(timeOrder_.cbegin(),timeOrder_.cend(),deviceNs,
        [this](int index,quint64 wanted) { return entries().at(index).deviceNs<wanted; });
    if (it==timeOrder_.cend()) return false;
    cursor_=*it;
    return true;
}

QString ReplaySource::kindName(RecordingKind kind) {
    switch (kind) {
    case RecordingKind::Snapshot:return QStringLiteral("系统快照");
    case RecordingKind::FastEwf:return QStringLiteral("高速 EWF1");
    case RecordingKind::PointJson:return QStringLiteral("点事件 JSON");
    case RecordingKind::Config:return QStringLiteral("配置");
    case RecordingKind::Marker:return QStringLiteral("标记");
    case RecordingKind::Gap:return QStringLiteral("缺口 Gap");
    case RecordingKind::ConditionJson:return QStringLiteral("条件段 JSON");
    }
    return QStringLiteral("未知块");
}

} // namespace monitor
