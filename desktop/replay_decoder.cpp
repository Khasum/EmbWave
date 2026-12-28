#include "replay_decoder.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace monitor {

namespace {
QString invalidText(const QString &channel,const QString &error) {
    return channel+" 校验失败"+(error.isEmpty()?QString{}:" · "+error.left(160));
}
}

ReplayDecodeStats ReplayDecoder::decode(const ReplaySource &source,const QString &expectedArch) {
    stats_={};
    statuses_.clear();
    statuses_.resize(source.size());
    system_=LiveModel{};
    fast_=FastHistory{};
    arch_=expectedArch.isEmpty()?source.metadata().value("arch").toString():expectedArch;
    for (int i=0;i<source.entries().size();++i) {
        const auto &entry=source.entries().at(i);
        QString status;
        QString error;
        switch (entry.kind) {
        case RecordingKind::Snapshot:
            if (system_.apply(entry.payload,arch_,{},error,1000,0)) {
                ++stats_.snapshots;
                status="系统快照有效";
            } else {
                ++stats_.invalid;
                status=invalidText("系统快照",error);
                stats_.errors.append(QString("序号 %1 · %2").arg(entry.sequence).arg(status));
            }
            break;
        case RecordingKind::Config: {
            const auto object=QJsonDocument::fromJson(entry.payload).object();
            if (object.isEmpty() || !applyConfig(object,status)) {
                ++stats_.invalid;
                if (status.isEmpty()) status="配置无法识别";
                stats_.errors.append(QString("序号 %1 · %2").arg(entry.sequence).arg(status));
            } else ++stats_.configs;
            break;
        }
        case RecordingKind::FastEwf:
            if (fast_.ingest(entry.payload)) {
                ++stats_.fastBlocks;
                status="EWF1 有效";
            } else {
                ++stats_.invalid;
                status="EWF1 校验失败 · 缺少或不匹配采集配置";
                stats_.errors.append(QString("序号 %1 · %2").arg(entry.sequence).arg(status));
            }
            break;
        case RecordingKind::PointJson: {
            const auto document=QJsonDocument::fromJson(entry.payload);
            const auto object=document.object();
            if (document.isObject() && !object.value("type").toString().isEmpty()) {
                ++stats_.pointFrames;
                status="点 JSON 已保留";
            } else {
                ++stats_.invalid;
                status="点 JSON 无效";
                stats_.errors.append(QString("序号 %1 · %2").arg(entry.sequence).arg(status));
            }
            break;
        }
        case RecordingKind::Gap:
            ++stats_.gaps;
            status="缺口已保留，不用零值填补";
            break;
        case RecordingKind::Marker:
            status="标记已保留";
            break;
        }
        statuses_[i]=status;
    }
    return stats_;
}

bool ReplayDecoder::applyConfig(const QJsonObject &object,QString &status) {
    const auto type=object.value("type").toString();
    if (type=="fast-config") {
        const auto values=object.value("ids").toArray();
        QList<int> ids;
        for (const auto &value:values) ids.append(value.toInt(-1));
        const auto revision=quint32(object.value("revision").toInt());
        if (!revision || !fast_.configure(revision,object.value("periodUs").toInt(),ids,
                                          object.value("count").toInt())) {
            status="FAST 配置无效";
            return false;
        }
        status="FAST 配置已应用";
        return true;
    }
    if (type=="point-config") {
        status="点计划已保留，等待点位模型回放适配";
        return true;
    }
    if (object.value("fast").toInt()==1 && fast_.catalog(object)) {
        status="Watch 变量目录已应用";
        return true;
    }
    if (!type.isEmpty()) {
        status="配置已保留 · "+type;
        return true;
    }
    return false;
}

} // namespace monitor
