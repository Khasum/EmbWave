#include "fast_history.h"
#include <QJsonArray>
#include <QtEndian>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace monitor {
namespace {
qint64 asSigned(quint64 raw,int size) {
    const auto sign=quint64(1)<<(size*8-1);
    return std::bit_cast<qint64>((raw^sign)-sign);
}
}
double FastVariable::number(quint64 raw) const {
    switch (kind) {
    case 'b': return raw!=0;
    case 'f': return size==4 ? std::bit_cast<float>(quint32(raw)) : std::bit_cast<double>(raw);
    case 'i': return double(asSigned(raw,size));
    default: return double(raw);
    }
}

QString FastVariable::text(quint64 raw) const {
    if (kind=='i') return QString::number(asSigned(raw,size));
    if (kind=='u') return QString::number(raw);
    if (kind=='b') return raw?"1":"0";
    return QString::number(number(raw),'g',size==4?9:17);
}

QColor FastHistory::color(int i) {
    static const QColor colors[]{"#19cde3","#32d19f","#f8ae41","#bb98ff",
                                  "#fc7978","#8acd59","#61aaff","#ea85c4"};
    return colors[i%8];
}

bool FastHistory::catalog(const QJsonObject &obj) {
    const auto list=obj["variables"].toArray();
    if (!vars_.empty() || obj["fast"].toInt()!=1 || list.isEmpty() || list.size()>4096) return false;
    QList<FastVariable> vars;
    for (auto v:list) {
        const auto o=v.toObject();
        const auto name=o["name"].toString(),type=o["type"].toString(),kind=o["kind"].toString();
        const int n=o["size"].toInt();
        if (name.isEmpty() || name.size()>256 || type.isEmpty() || type.size()>128 ||
            kind.size()!=1 || !QString("ufib").contains(kind) || (n!=1 && n!=2 && n!=4 && n!=8) ||
            (kind=="f" && n<4) || (kind=="b" && n!=1)) return false;
        vars.append({name,type,kind.front().toLatin1(),n});
    }
    vars_=std::move(vars);
    return true;
}

bool FastHistory::configure(quint32 rev,int periodUs,const QList<int> &ids,int count) {
    if (rev<=rev_ || periodUs<100 || periodUs>1000000 || ids.size()>8 ||
        count<0 || count>600000 || (count && ids.empty())) return false;
    for (qsizetype k=0;k<ids.size();++k) {
        const int id=ids.at(k);
        if (id<0 || id>=vars_.size() || ids.indexOf(id)!=k) return false;
    }
    if (count || limit_) {blocks_.clear(); firstRow_=0; lastNs_=0;}
    rev_=rev; period_=periodUs; ids_=ids; limit_=count;
    samples_=startNs_=missed_=0;
    peak_=0;
    complete_=false;
    return true;
}

bool FastHistory::ingest(QByteArrayView bytes) {
    if (bytes.size()<24 || !bytes.startsWith("EWF1")) return false;
    auto u32=[&](int i){return qFromLittleEndian<quint32>(bytes.data()+i);};
    auto u64=[&](int i){return qFromLittleEndian<quint64>(bytes.data()+i);};
    const auto rev=u32(4),period=u32(8),n=u32(12),rows=u32(16),flags=u32(20);
    if (!rev || rev>rev_ || period<100 || period>1000000 || !n || n>8 || rows<1 || rows>256 || flags>1 ||
        bytes.size()!=24+rows*(24+8*n)) return false;
    if (rev<rev_) return true;
    if (complete_ || int(n)!=ids_.size() || int(period)!=period_ ||
        (limit_ && samples_+rows>quint64(limit_)) || bool(flags)!=(limit_ && samples_+rows==quint64(limit_))) return false;
    // Validate the entire batch before touching the history.
    quint64 prev=lastNs_;
    for (quint32 i=0,offset=24;i<rows;++i,offset+=24+8*n) {
        const auto ns=u64(offset+8);
        if (u64(offset)!=samples_+i+1 || !ns || ns>quint64(INT64_MAX) || ns<=prev) return false;
        // The collector zero-extends the raw bytes, even for signed fields.
        for (quint32 k=0;k<n;++k) {
            const auto size=vars_.at(ids_.at(k)).size;
            if (size<8 && u64(offset+24+8*k)>>(8*size)) return false;
        }
        prev=ns;
    }
    for (quint32 i=0,offset=24;i<rows;++i,offset+=24+8*n) {
        FastRecord r{u64(offset),u64(offset+8),u32(offset+16),u32(offset+20)};
        for (quint32 k=0;k<n;++k) r.raw[k]=u64(offset+24+8*k);
        if (!samples_++) startNs_=r.ns;
        lastNs_=r.ns;
        missed_+=r.missed;
        peak_=std::max(peak_,r.span);
        if (blocks_.empty() || blocks_.back()->version!=rev_ || blocks_.back()->rows.size()>=512) {
            blocks_.push_back(std::make_shared<Block>(Block{rev_,ids_,{}}));
            blocks_.back()->rows.reserve(512);
        } else if (!blocks_.back().unique()) blocks_.back()=std::make_shared<Block>(*blocks_.back());
        blocks_.back()->rows.append(r);
    }
    // Keep at most ~60 MiB of raw groups and 60 s of rolling data. A finite
    // capture is capped at 600k groups and retains the entire requested span.
    if (!limit_) {
        constexpr quint64 duration=60000000000ULL;
        const quint64 cutoff=lastNs_>duration ? lastNs_-duration : 0;
        while (blocks_.size()>1200 || blocks_.front()->rows.constLast().ns<cutoff)
            blocks_.pop_front();
        // At 1 Hz one block alone covers more than eight minutes. Advance
        // within it without copying or altering the data of a paused view.
        const auto &front=blocks_.front()->rows;
        firstRow_=std::lower_bound(front.cbegin(),front.cend(),cutoff,
            [](const FastRecord &r,quint64 t){return r.ns<t;})-front.cbegin();
    }
    complete_=flags;
    return true;
}

qint64 FastHistory::firstUs() const {
    return blocks_.empty()?0:qint64(blocks_.front()->rows.at(firstRow_).ns/1000);
}

double FastHistory::rate() const {
    return samples_>1 ? (samples_-1)*1.e9/(lastNs_-startNs_) : 0;
}

FastHistory::Timing FastHistory::recentTiming() const {
    // Bound UI work regardless of capture duration. Never measure a period
    // across a subscription change or a row outside the retained history.
    QVector<quint64> spans,deltas;
    constexpr int cap=4096;
    const quint64 periodNs=quint64(period_)*1000;
    quint64 next=0;
    for (auto it=blocks_.crbegin();it!=blocks_.crend() && spans.size()<cap;++it) {
        if ((*it)->version!=rev_) break;
        const auto &rows=(*it)->rows;
        const auto from=(*it)==blocks_.front()?firstRow_:0;
        for (auto i=rows.size();i>from && spans.size()<cap;) {
            const auto &r=rows.at(--i);
            if (next) {
                const auto dt=next-r.ns;
                deltas.append(dt>periodNs?dt-periodNs:periodNs-dt);
            }
            spans.append(r.span);
            next=r.ns;
        }
    }
    auto p99=[](QVector<quint64> &v)->quint64 {
        if (v.empty()) return 0;
        auto at=v.begin()+(v.size()*99-1)/100;
        std::nth_element(v.begin(),at,v.end());
        return *at;
    };
    return {int(spans.size()),p99(spans),p99(deltas)};
}

QStringList FastHistory::readings(qint64 us,qint64 *snapped) const {
    QStringList values;
    if (blocks_.empty()) return values;
    const quint64 ns=us>=lastUs() ? lastNs_ : quint64(std::max<qint64>(0,us))*1000;
    auto it=std::lower_bound(blocks_.begin(),blocks_.end(),ns,
        [](const auto &b,quint64 t){return b->rows.constLast().ns<t;});
    if (it==blocks_.end()) --it;
    const auto &list=(*it)->rows;
    const auto begin=list.cbegin()+(it==blocks_.begin()?firstRow_:0);
    auto p=std::lower_bound(begin,list.cend(),ns,
        [](const FastRecord &r,quint64 t){return r.ns<t;});
    if (p==list.cend()) --p;
    const FastRecord *best=&*p;
    if (best->ns>ns) {
        if (p!=begin) {
            if (ns-(p-1)->ns<best->ns-ns) best=&*(p-1);
        } else if (it!=blocks_.begin() && ns-(*(it-1))->rows.constLast().ns<best->ns-ns) {
            --it;
            best=&(*it)->rows.constLast();
        }
    }
    if (snapped) *snapped=qint64(best->ns/1000);
    for (int id:ids_) {
        const int slot=int((*it)->ids.indexOf(id));
        values.append(slot<0 ? QString("—") : vars_.at(id).text(best->raw[slot]));
    }
    return values;
}

QList<FastRangeStat> FastHistory::rangeStats(qint64 firstUs,qint64 lastUs) const {
    QList<FastRangeStat> result;
    const qint64 low=std::min(firstUs,lastUs), high=std::max(firstUs,lastUs);
    result.reserve(ids_.size());
    for (const int id:ids_) {
        const auto &var=vars_.at(id);
        FastRangeStat stat;
        stat.name=var.name;
        bool have=false;
        quint64 minimum=0,maximum=0;
        QVector<quint64> values;
        long double sum=0;
        const auto less=[&](quint64 a,quint64 b) {
            if (var.kind=='i') return asSigned(a,var.size)<asSigned(b,var.size);
            if (var.kind=='f') return var.number(a)<var.number(b);
            return a<b;
        };
        for (const auto &block:blocks_) {
            const int slot=int(block->ids.indexOf(id));
            const auto &rows=block->rows;
            const auto begin=block==blocks_.front()?firstRow_:0;
            if (slot<0) {
                for (qsizetype i=begin;i<rows.size();++i) {
                    const qint64 us=qint64(rows.at(i).ns/1000);
                    if (us>=low && us<=high) ++stat.gaps;
                }
                continue;
            }
            for (qsizetype i=begin;i<rows.size();++i) {
                const auto &row=rows.at(i);
                const qint64 us=qint64(row.ns/1000);
                if (us<low) continue;
                if (us>high) break;
                const auto raw=row.raw[slot];
                if ((var.kind=='f' && !std::isfinite(var.number(raw))) || row.missed) {
                    stat.gaps+=row.missed?row.missed:1;
                    if (var.kind=='f' && !std::isfinite(var.number(raw))) continue;
                }
                if (!have) {
                    minimum=maximum=raw;
                    have=true;
                } else {
                    if (less(raw,minimum)) minimum=raw;
                    if (less(maximum,raw)) maximum=raw;
                }
                values.append(raw);
                sum+=var.number(raw);
                ++stat.samples;
            }
        }
        if (have) {
            stat.minimum=var.text(minimum);
            stat.maximum=var.text(maximum);
            stat.average=QString::number(double(sum/stat.samples),'g',15);
            std::sort(values.begin(),values.end(),less);
            const auto percentile=[&](int p) {
                // Nearest-rank percentile. The rank is at least one, and the
                // result remains an exact source value for integer channels.
                const qsizetype rank=std::max<qsizetype>(1,(values.size()*p+99)/100);
                return var.text(values.at(std::min(rank-1,values.size()-1)));
            };
            stat.p95=percentile(95);
            stat.p99=percentile(99);
        } else {
            stat.minimum=stat.maximum=stat.average=stat.p95=stat.p99="—";
        }
        result.append(std::move(stat));
    }
    return result;
}

QList<WatchTrace> FastHistory::traces(qint64 endUs,int windowMs,int pixels) const {
    QList<WatchTrace> result;
    const qint64 start=endUs-qint64(windowMs)*1000;
    // Min/max reduction precedes conversion to strings and double coordinates.
    // Integer extrema compare raw bits so adjacent values above 2^53 survive.
    const qint64 bucket=std::max<qint64>(1,(endUs-start)/std::max(1,pixels));
    for (int k=0;k<ids_.size();++k) {
        const int id=ids_.at(k);
        const auto &var=vars_.at(id);
        WatchTrace trace{var.name,color(k),{}};
        struct Point {quint64 ns,raw;};
        Point first{},low{},high{},last{};
        quint64 writtenNs=0;
        qint64 bin=-1;
        auto less=[&](quint64 a,quint64 b) {
            if (var.kind=='i') return asSigned(a,var.size)<asSigned(b,var.size);
            if (var.kind=='f') return var.number(a)<var.number(b);
            return a<b;
        };
        auto flush=[&]{
            if (bin<0) return;
            if (low.ns>high.ns) std::swap(low,high);
            for (auto pt:{first,low,high,last}) {
                if (pt.ns<=writtenNs) continue;
                writtenNs=pt.ns;
                trace.points.append({qint64(pt.ns/1000),var.number(pt.raw),var.kind=='f'?QString{}:var.text(pt.raw)});
            }
            bin=-1;
        };
        quint32 revision=0;
        for (const auto &b:blocks_) {
            if (qint64(b->rows.constFirst().ns/1000)>endUs) break;
            if (qint64(b->rows.constLast().ns/1000)<start) continue;
            const int slot=int(b->ids.indexOf(id));
            if (slot<0) continue;
            const auto &rows=b->rows;
            for (qsizetype j=b==blocks_.front()?firstRow_:0;j<rows.size();++j) {
                const auto &r=rows.at(j);
                const qint64 t=r.ns/1000;
                if (t<start || t>endUs) continue;
                const quint64 raw=r.raw[slot];
                const bool invalid=var.kind=='f' && !std::isfinite(var.number(raw));
                const auto cell=(t-start)/bucket;
                const bool gap=invalid || r.missed || revision!=b->version;
                revision=b->version;
                if (gap || bin!=cell) flush();
                if (gap && !trace.points.isEmpty() && std::isfinite(trace.points.last().value)) {
                    // When no whole microsecond is free, put the break after
                    // the previous point at its own displayed timestamp.
                    const auto previous=trace.points.last().us;
                    trace.points.append({std::clamp(t-1,previous,previous+1),std::numeric_limits<double>::quiet_NaN()});
                }
                if (invalid) continue;
                last={r.ns,raw};
                if (bin<0) {bin=cell;first=low=high=last;}
                if (less(raw,low.raw)) low=last;
                if (less(high.raw,raw)) high=last;
            }
        }
        flush();
        result.append(std::move(trace));
    }
    return result;
}
} // namespace monitor
