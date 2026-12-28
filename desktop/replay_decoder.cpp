#include "replay_decoder.h"

#include <algorithm>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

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
    states_.clear();
    states_.resize(source.size());
    system_=LiveModel{};
    fast_=FastHistory{};
    pointEvery_.clear();
    pointFields_.clear();
    pointOffsets_.clear();
    pointSelectedIds_.clear();
    pointFieldsReady_.clear();
    pointHistories_.clear();
    pointBuildId_.clear();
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
            if (document.isObject() && applyPoint(object,status)) {
                ++stats_.pointFrames;
            } else {
                ++stats_.invalid;
                if (status.isEmpty()) status="点 JSON 无效";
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
        auto &state=states_[i];
        state.snapshots=stats_.snapshots;
        state.fastBlocks=stats_.fastBlocks;
        state.pointFrames=stats_.pointFrames;
        state.pointEvents=stats_.pointEvents;
        state.pointSamples=stats_.pointSamples;
        state.configs=stats_.configs;
        state.gaps=stats_.gaps;
        state.invalid=stats_.invalid;
        if (stats_.snapshots) {
            const auto &device=system_.device();
            state.hasSystem=true;
            state.arch=device.arch;
            state.collectorVersion=device.collectorVersion;
            state.processCount=device.processCount;
            state.threadCount=device.threadCount;
            state.cpu=device.cpu;
            state.memoryGB=device.memoryGB;
        }
        state.fastSamples=fast_.samples();
        state.fastMissed=fast_.missed();
        state.fastRate=fast_.rate();
        for (const auto id:fast_.selected())
            if (id>=0 && id<fast_.variables().size()) state.fastVariables.append(fast_.variables().at(id).name);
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
        const auto tokens=object.value("command").toString().split(' ',Qt::SkipEmptyParts);
        if (tokens.size()<3 || tokens.first()!="GROUP") {
            status="点计划命令无效";
            return false;
        }
        QHash<QString,int> every,fields;
        QHash<QString,quint64> offsets;
        QHash<QString,QList<int>> selected;
        for (int i=2;i<tokens.size();++i) {
            const auto parts=tokens.at(i).split(':');
            bool ok=false;
            const int n=parts.value(4).toInt(&ok);
            bool tidOk=false,startOk=false,offsetOk=false;
            const int tid=parts.value(1).toInt(&tidOk);
            const auto start=parts.value(2).toULongLong(&startOk);
            const auto offset=parts.value(3).toULongLong(&offsetOk);
            if (parts.size()!=6 || parts.at(0).isEmpty() || !ok || n<1 || n>1000000 ||
                !tidOk || tid<=0 || !startOk || !start || !offsetOk || !offset) {
                status="点计划命令无效";
                return false;
            }
            const auto ids=parts.at(5);
            QList<int> idsList;
            if (ids!="-") {
                const auto list=ids.split(',',Qt::SkipEmptyParts);
                if (list.isEmpty()) {status="点计划变量列表无效";return false;}
                for (const auto &text:list) {
                    bool idOk=false;
                    const int id=text.toInt(&idOk);
                    if (!idOk || id<0 || id>7 || idsList.contains(id)) {
                        status="点计划变量列表无效";
                        return false;
                    }
                    idsList.append(id);
                }
            }
            every.insert(parts.at(0),n);
            fields.insert(parts.at(0),idsList.size());
            offsets.insert(parts.at(0),offset);
            selected.insert(parts.at(0),idsList);
        }
        pointEvery_=std::move(every);
        pointFields_=std::move(fields);
        pointOffsets_=std::move(offsets);
        pointSelectedIds_=std::move(selected);
        pointBuildId_=object.value("buildId").toString();
        pointFieldsReady_.clear();
        pointHistories_.clear();
        status="点计划已应用";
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

bool ReplayDecoder::applyPoint(const QJsonObject &object,QString &status) {
    const auto type=object.value("type").toString();
    if (type.isEmpty()) {status="点 JSON 无效";return false;}
    if (type=="locals") {
        if (pointEvery_.isEmpty()) {status="局部变量目录缺少点计划";return false;}
        if (!pointBuildId_.isEmpty() && object.value("buildId").toString()!=pointBuildId_) {
            status="局部变量目录 Build ID 不匹配";
            return false;
        }
        bool matched=false;
        QList<PointField> fields;
        QString note;
        if (!parsePointFields(object,fields,note)) {
            status="局部变量目录无效";
            return false;
        }
        const auto offset=object.value("offset").toString().toULongLong();
        for (auto it=pointOffsets_.cbegin();it!=pointOffsets_.cend();++it) {
            if (it.value()!=offset) continue;
            const auto ids=pointSelectedIds_.value(it.key());
            if (std::any_of(ids.cbegin(),ids.cend(),[&](int id) {
                return id<0 || id>=fields.size() || !fields.at(id).reason.isEmpty();
            })) {
                status="局部变量目录与点计划字段不匹配";
                return false;
            }
            pointFields_[it.key()]=ids.size();
            pointFieldsReady_.insert(it.key());
            matched=true;
        }
        if (!matched) {status="局部变量目录缺少匹配源码偏移";return false;}
        status="局部变量目录已通过校验";
        return true;
    }
    if (type=="threads" || type=="armed" || type=="started" || type=="idle") {
        status="点协议已保留 · "+type;
        return true;
    }
    if (type=="failed") {
        const auto tag=object.value("tag").toString();
        if (!pointEvery_.contains(tag)) {status="点失败回执缺少点计划";return false;}
        status="点采集失败 · "+object.value("message").toString().left(120);
        return true;
    }
    if (type!="events" && type!="done") {
        status="点协议已保留 · "+type;
        return true;
    }
    const auto tag=object.value("tag").toString();
    if (!pointEvery_.contains(tag)) {status="点事件缺少匹配计划";return false;}
    const auto events=object.value("events").toArray();
    int fields=pointFields_.value(tag,-1);
    if (fields<0 || !pointFieldsReady_.contains(tag)) {status="点事件缺少已验证变量目录";return false;}
    if (!pointHistories_.contains(tag))
        pointHistories_.insert(tag,PointHistory(pointEvery_.value(tag),fields));
    auto &history=pointHistories_[tag];
    if (!history.append(object,type=="done")) {
        status="点事件校验失败 · 计数、时间或字段不匹配";
        return false;
    }
    stats_.pointEvents+=events.size();
    stats_.pointSamples+=events.size();
    status=type=="done"?"点事件完成并通过校验":"点事件通过校验";
    return true;
}

} // namespace monitor
