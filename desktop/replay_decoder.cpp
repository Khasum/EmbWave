#include "replay_decoder.h"
#include "conditional_point.h"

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
    pointSites_.clear();
    sourceSites_.clear();
    pointFieldsCatalog_.clear();
    frameLaneSpecs_.clear();
    frames_=FrameHistory{};
    frameTags_.clear();
    frameStatus_.clear();
    frameBuildId_.clear();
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
        case RecordingKind::ConditionJson: {
            ConditionalPointRule rule;
            CaptureSegment segment;
            if (decodeConditionalSegment(entry.payload,rule,segment,error)) {
                ++stats_.conditionSegments;
                status="条件段有效 · "+rule.tag;
            } else {
                ++stats_.invalid;
                status=invalidText("条件段",error);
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
        state.conditionSegments=stats_.conditionSegments;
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
    rebuildFrames();
    stats_.frameRows=frames_.window().size();
    return stats_;
}

bool ReplayDecoder::applyConfig(const QJsonObject &object,QString &status) {
    const auto type=object.value("type").toString();
    if (type=="frame-config") {
        frameLaneSpecs_.clear();
        frames_=FrameHistory{};
        frameTags_.clear();
        frameBuildId_.clear();
        if (object.value("version").toInt(1)!=1 || !object.value("lanes").isArray()) {
            status="帧关联配置无效";
            return false;
        }
        const auto buildId=object.value("buildId").toString();
        if (!buildId.isEmpty() && !pointBuildId_.isEmpty() && buildId!=pointBuildId_) {
            status="帧关联配置 Build ID 不匹配";
            return false;
        }
        const auto values=object.value("lanes").toArray();
        frameBuildId_=buildId;
        if (values.isEmpty()) {
            frameLaneSpecs_.clear();
            frames_=FrameHistory{};
            frameTags_.clear();
            frameStatus_="帧关联已关闭";
            status=frameStatus_;
            return true;
        }
        if (values.size()<2 || values.size()>16) {
            status="帧关联阶段数量无效";
            return false;
        }
        QList<FrameLaneSpec> specs;
        QSet<QString> tags;
        for (const auto &value:values) {
            const auto lane=value.toObject();
            const auto tag=lane.value("tag").toString();
            const int keyId=lane.value("keyId").toInt(-1);
            const int qualifierId=lane.value("qualifierId").toInt(-1);
            if (tag.isEmpty() || tags.contains(tag) || keyId<0 || qualifierId<-1 || keyId==qualifierId) {
                status="帧关联阶段或字段无效";
                return false;
            }
            tags.insert(tag);
            specs.append({tag,keyId,qualifierId});
        }
        frameLaneSpecs_=std::move(specs);
        frames_=FrameHistory{};
        frameTags_.clear();
        frameStatus_="帧关联配置已应用，等待局部变量目录";
        status=frameStatus_;
        return true;
    }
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
        pointSites_.clear();
        sourceSites_.clear();
        pointFieldsCatalog_.clear();
        QHash<QString,QString> sites;
        if (object.value("sites").isArray()) {
            QSet<QString> seen;
            for (const auto &value:object.value("sites").toArray()) {
                const auto site=value.toObject();
                const auto tag=site.value("tag").toString();
                const auto path=site.value("path").toString();
                const int line=site.value("line").toInt(-1);
                if (tag.isEmpty() || path.isEmpty() || line<0 || seen.contains(tag)) {
                    status="源码位置目录无效";
                    return false;
                }
                seen.insert(tag);
                auto text=path+(line?":"+QString::number(line):QString());
                const auto instruction=site.value("instruction").toString();
                if (!instruction.isEmpty()) text+="  ·  "+instruction;
                sites.insert(tag,text);
                sourceSites_.insert(tag,{path,line,instruction});
            }
        }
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
        pointSites_=std::move(sites);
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
            pointFieldsCatalog_[it.key()]=fields;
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

bool ReplayDecoder::rebuildFrames() {
    frames_=FrameHistory{};
    frameTags_.clear();
    if (frameLaneSpecs_.isEmpty()) {
        frameStatus_="没有帧关联配置，不能重建业务帧";
        return false;
    }
    if (!frameBuildId_.isEmpty() && !pointBuildId_.isEmpty() && frameBuildId_!=pointBuildId_) {
        frameStatus_="帧关联配置 Build ID 不匹配";
        return false;
    }
    QList<FrameLane> lanes;
    for (const auto &spec:frameLaneSpecs_) {
        if (!pointFieldsReady_.contains(spec.tag)) {
            frameStatus_="帧关联缺少 "+spec.tag+" 的局部变量目录";
            return false;
        }
        const auto selected=pointSelectedIds_.value(spec.tag);
        const int key=selected.indexOf(spec.keyId);
        const int qualifier=spec.qualifierId<0?-1:selected.indexOf(spec.qualifierId);
        if (key<0 || (spec.qualifierId>=0 && qualifier<0) || key==qualifier) {
            frameStatus_="帧关联字段不在已采集变量中 · "+spec.tag;
            return false;
        }
        lanes.append({spec.tag,key,qualifier});
        frameTags_.append(spec.tag);
    }
    if (!frames_.reset(lanes)) {
        frameStatus_="帧关联阶段配置无法建立";
        frameTags_.clear();
        return false;
    }
    struct Item {QString tag; PointEvent event;};
    QList<Item> items;
    for (const auto &spec:frameLaneSpecs_) {
        const auto it=pointHistories_.constFind(spec.tag);
        if (it==pointHistories_.cend()) continue;
        for (const auto &event:it.value().events()) items.append({spec.tag,event});
    }
    std::sort(items.begin(),items.end(),[](const Item &a,const Item &b) {
        if (a.event.ns!=b.event.ns) return a.event.ns<b.event.ns;
        if (a.event.ordinal!=b.event.ordinal) return a.event.ordinal<b.event.ordinal;
        return a.tag<b.tag;
    });
    for (const auto &item:items) frames_.append(item.tag,item.event);
    frameStatus_=QString("帧关联已重建 · %1 个阶段 · %2 帧")
        .arg(frameTags_.size()).arg(frames_.window().size());
    if (frames_.invalid()) frameStatus_+=QString(" · %1 条事件缺少可用业务键").arg(frames_.invalid());
    return true;
}

PointGroup ReplayDecoder::pointGroup() const {
    PointGroup group;
    QSet<QString> tagSet;
    for (auto it=pointHistories_.cbegin();it!=pointHistories_.cend();++it) tagSet.insert(it.key());
    for (auto it=pointFieldsCatalog_.cbegin();it!=pointFieldsCatalog_.cend();++it) tagSet.insert(it.key());
    for (const auto &tag:frameTags_) tagSet.insert(tag);
    QStringList tags=tagSet.values();
    std::sort(tags.begin(),tags.end());
    for (const auto &tag:tags) {
        PointTrack track;
        track.enabled=true;
        track.catalogued=true;
        track.fields=pointFieldsCatalog_.value(tag);
        const auto selected=pointSelectedIds_.value(tag);
        for (const auto id:selected) {
            const auto field=std::find_if(track.fields.cbegin(),track.fields.cend(),
                [id](const PointField &candidate){return candidate.id==id;});
            if (field!=track.fields.cend()) track.chosen.append(*field);
        }
        track.capture=track.chosen;
        const auto history=pointHistories_.constFind(tag);
        if (history!=pointHistories_.cend()) track.history=history.value();
        group.tracks[tag]=std::move(track);
    }
    group.frames=frames_;
    return group;
}

} // namespace monitor
