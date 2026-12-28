#include "point_group.h"

#include <QJsonArray>
#include <QSet>
#include <algorithm>

namespace monitor {

void PointTrack::begin(quint64 address) {
    recordedThread=thread;
    recordedTid=tid;
    recordedEvery=every;
    capture=chosen;
    history=PointHistory(every,int(chosen.size()));
    sinceRows.invalidate();
    frozen.reset();
    markers[0]=markers[1]=0;
    cursor=0;
    viewEnd=0;
    error.clear();
    pc=address;
    running=true;
    stopping=false;
}

QString PointGroup::nextTag() const {
    for (int i=0;i<limit;++i) {
        const QString tag(QChar('A'+i));
        if (!tracks.contains(tag)) return tag;
    }
    return {};
}

PointTrack *PointGroup::find(const QString &tag) {
    auto it=tracks.find(tag);
    return it==tracks.end()?nullptr:&it->second;
}

int PointGroup::running() const {
    return int(std::count_if(tracks.begin(),tracks.end(),[](const auto &row){return row.second.running;}));
}

QMap<int,int> PointGroup::demand() const {
    QMap<int,int> result;
    for (const auto &[tag,t]:tracks) if (t.enabled && t.tid>0) ++result[t.tid];
    return result;
}

QString PointGroup::validate(bool checkBudget) const {
    QSet<QPair<int,quint64>> used;
    for (const auto &[tag,t]:tracks) if (t.enabled) {
        if (!t.catalogued || t.tid<=0 || !t.start.toULongLong() || t.every<1 || t.every>1000000)
            return QString("请为采集点 %1 选择有效线程并核对位置。").arg(tag);
        const auto key=qMakePair(t.tid,t.source.offset);
        if (used.contains(key))
            return QString("采集点 %1 与已有点的线程和指令相同，请改选线程或取消勾选。").arg(tag);
        used.insert(key);
        QSet<int> ids;
        for (const auto &f:t.chosen) {
            if (f.id<0 || f.id>=t.fields.size() || !t.fields[f.id].reason.isEmpty() ||
                t.fields[f.id]!=f || ids.contains(f.id) || ids.size()>=8)
                return QString("采集点 %1 的变量目录已变化，请重新选择。").arg(tag);
            ids.insert(f.id);
        }
    }
    if (used.isEmpty()) return "请至少勾选一个采集点。";
    if (checkBudget) {
        const auto need=demand();
        for (auto it=need.cbegin();it!=need.cend();++it) {
            auto b=budget.constFind(it.key());
            if (b==budget.cend()) return "请重新检测执行断点槽位。";
            if (it.value()>b->available)
                return QString("TID %1 需要 %2 个槽位，实测可用 %3 个。请减少采集点或释放占用。")
                    .arg(it.key()).arg(it.value()).arg(b->available);
        }
    }
    return {};
}

QByteArray PointGroup::command(const QString &build) const {
    QByteArray cmd="GROUP "+build.toLatin1();
    for (const auto &[tag,t]:tracks) if (t.enabled) {
        QByteArrayList ids;
        for (const auto &f:t.chosen) ids.append(QByteArray::number(f.id));
        cmd+=' '+tag.toLatin1()+':'+QByteArray::number(t.tid)+':'+t.start.toLatin1()+':'+
              QByteArray::number(t.source.offset)+':'+QByteArray::number(t.every)+':'+
              (ids.isEmpty()?QByteArray("-"):ids.join(','));
    }
    return cmd;
}

bool PointGroup::acknowledge(const QJsonObject &obj) {
    const auto tag=obj["tag"].toString();
    auto *t=find(tag);
    auto address=obj["pc"].toString().toULongLong();
    if (!t || !t->enabled || pending.contains(tag) || !address || obj["tid"].toInt()!=t->tid ||
        obj["offset"].toString()!=QString::number(t->source.offset) || obj["every"].toInt()!=t->every) return false;
    QJsonArray ids;
    for (const auto &f:t->chosen) ids.append(f.id);
    if ((obj.contains("ids") && !obj["ids"].isArray()) || obj["ids"].toArray()!=ids) return false;
    pending.insert(tag,address);
    t->conditionDevice=obj.value("conditionDevice").toBool(false);
    return true;
}

bool PointGroup::begin(int count,const QList<FrameLane> &lanes) {
    if (count<=0 || pending.size()!=count || running()) return false;
    for (const auto &[tag,t]:tracks) if (t.enabled!=pending.contains(tag)) return false;
    for (const auto &lane:lanes) {
        const auto *t=find(lane.tag);
        if (!t || !t->enabled || lane.key>=t->chosen.size() || lane.qualifier>=t->chosen.size()) return false;
    }
    if (!frames.reset(lanes)) return false;
    for (auto &[tag,t]:tracks) if (t.enabled) t.begin(pending.value(tag));
    pending.clear();
    return true;
}

bool PointGroup::ingest(const QJsonObject &obj) {
    const auto tag=obj["tag"].toString();
    auto *t=find(tag);
    if (!t || !t->running) return false;
    const auto type=obj["type"].toString();
    if (type=="failed") {
        t->error=obj["message"].toString("设备已停止此点").left(240);
    } else {
        const bool final=type=="done";
        const auto before=t->history.received();
        if ((!final && type!="events") || !t->history.append(obj,final)) return false;
        if (const auto added=t->history.received()-before;added) {
            t->sinceRows.start();
            // Append only new rows from a fully validated batch, even while
            // this point's presentation is paused. The raw ring may be full.
            if (!frames.lanes().empty()) {
                const auto &rows=t->history.events();
                for (auto it=rows.end()-std::ptrdiff_t(added);it!=rows.end();++it)
                    frames.append(tag,*it);
            }
        }
        if (!final) return true;
    }
    t->running=t->stopping=false;
    return true;
}

void PointGroup::interrupt(const QString &reason) {
    pending.clear();
    for (auto &[tag,t]:tracks) if (t.running) {
        t.error=reason;
        t.running=t.stopping=false;
    }
}
} // namespace monitor
