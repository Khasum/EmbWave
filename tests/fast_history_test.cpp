#include "fast_history.h"

#include <QDebug>
#include <QJsonArray>
#include <QtEndian>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <utility>

using namespace monitor;

#define CHECK(expr) do { if (!(expr)) { qCritical() << #expr << "failed at" << __LINE__; return false; } } while (false)

namespace {
constexpr quint64 base = 8593000036000000ULL;
constexpr quint64 ms = 1000000;
constexpr quint64 top = std::numeric_limits<quint64>::max();
constexpr quint64 bottom = quint64(1) << 63;
constexpr qint64 origin = base / 1000;

QJsonObject field(QString name, QString kind, int size) {
    return {{"name",name},{"type",name},{"kind",kind},{"size",size}};
}

QJsonObject catalog() {
    return {{"fast",1},{"variables",QJsonArray{
        field("u64","u",8),field("i64","i",8),field("f32","f",4),field("f64","f",8),
        field("i8","i",1),field("i16","i",2),field("i32","i",4),field("flag","b",1)}}};
}

// Construct collector wire bytes, with no host padding or outer SSH length.
template<class T> void append(QByteArray &bytes, T value) {
    const auto v=qToLittleEndian(value);
    bytes.append(reinterpret_cast<const char*>(&v),sizeof v);
}

QByteArray header(quint32 rev,quint32 period,quint32 channels,quint32 rows,bool final) {
    QByteArray bytes("EWF1");
    for (auto n:{rev,period,channels,rows,quint32(final)}) append(bytes,n);
    return bytes;
}

QByteArray batch(quint32 rev,quint32 width,std::initializer_list<FastRecord> rows,
                 bool final=false,quint32 period=1000) {
    auto bytes=header(rev,period,width,quint32(rows.size()),final);
    for (const auto &r:rows) {
        append(bytes,r.seq);
        append(bytes,r.ns);
        append(bytes,r.span);
        append(bytes,r.missed);
        for (quint32 k=0;k<width;++k) append(bytes,r.raw[k]);
    }
    return bytes;
}

bool numeric() {
    FastHistory h;
    CHECK(!h.catalog({{"fast",1},{"variables",QJsonArray{field("a","u",8),field("b","f",2)}}}));
    CHECK(!h.catalog({{"fast",1},{"variables",QJsonArray{field("flag","b",2)}}}));
    CHECK(h.variables().empty()); // all-or-nothing catalog
    auto old=catalog();
    old.remove("fast");
    CHECK(!h.catalog(old));
    CHECK(h.catalog(catalog()) && !h.catalog(catalog()));
    h.configure(1,1000,{0,1,2,3,4,5,6,7},0);
    const auto fp=std::bit_cast<quint32>(-7.25f);
    const auto dp=std::bit_cast<quint64>(0.125);
    CHECK(h.ingest(batch(1,8,{
        {1,base,12,0,{top-1,bottom+1,fp,dp,0xff,0x8000,0x80000000,1}},
        {2,base+ms,59,0,{top,bottom,fp,dp,0x80,0x7fff,0x7fffffff,0}},
        {3,base+2*ms,21,0,{top-2,bottom+2}},
        {4,base+3*ms,9,0,{top-1,bottom+1}}})));
    CHECK(h.samples()==4 && h.rate()==1000 && h.missed()==0 && h.spanPeakNs()==59);
    CHECK(h.recentTiming().groups==4 && h.recentTiming().spanP99==59 && h.recentTiming().jitterP99==0);
    auto changed=h;
    CHECK(changed.configure(2,100,{0},0) && changed.recentTiming().groups==0);
    CHECK(changed.ingest(batch(2,1,{{1,base+5*ms,10,0},{2,base+5*ms+155000,20,1}},false,100)));
    CHECK(changed.recentTiming().groups==2 && changed.recentTiming().jitterP99==55000);
    const QStringList first{"18446744073709551614","-9223372036854775807","-7.25","0.125",
                            "-1","-32768","-2147483648","1"};
    const QStringList second{"18446744073709551615","-9223372036854775808","-7.25","0.125",
                             "-128","32767","2147483647","0"};
    CHECK(h.readings(origin)==first);
    CHECK(h.readings(origin+1000)==second);
    const auto stats=h.rangeStats(origin,origin+3000);
    CHECK(stats.size()==8 && stats[0].name=="u64" && stats[0].minimum=="18446744073709551613" &&
          stats[0].maximum=="18446744073709551615" && stats[0].p95=="18446744073709551615" &&
          stats[0].p99=="18446744073709551615" && stats[0].samples==4 && stats[0].gaps==0);
    CHECK(stats[1].minimum=="-9223372036854775808" && stats[1].maximum=="-9223372036854775806" &&
          stats[1].p95=="-9223372036854775806" && stats[1].p99=="-9223372036854775806" &&
          stats[1].samples==4);
    // All four timestamps are in one pixel. The first and last are equal.
    // Both interior extrema must survive, even when converted doubles coincide.
    const auto traces=h.traces(origin+4000,5,1);
    CHECK(traces.size()==8 && traces[0].points.size()==4 && traces[1].points.size()==4);
    for (int i=0;i<2;++i) {
        const auto &points=traces[i].points;
        CHECK(points[0].value==points[1].value);
        CHECK(points[0].exact==first[i] && points[1].exact==second[i]);
        CHECK(points[2].us==origin+2000 && points.last().exact==first[i]);
    }
    CHECK(traces[0].points[2].exact=="18446744073709551613");
    CHECK(traces[1].points[2].exact=="-9223372036854775806");
    CHECK(traces[2].points.first().value==-7.25 && traces[3].points.first().value==0.125);
    return true;
}

bool gapsAndRevision() {
    FastHistory h;
    CHECK(h.catalog(catalog()));
    h.configure(1,1000,{0,3},0);
    const auto nan=std::bit_cast<quint64>(std::numeric_limits<double>::quiet_NaN());
    CHECK(h.ingest(batch(1,2,{{1,base,31,0,{10,0}},{2,base+ms,20,0,{11,nan}},
                               {3,base+2*ms,80,0,{12,0}},{4,base+5*ms,15,2,{13,0}}})));
    CHECK(h.missed()==2 && h.spanPeakNs()==80 && h.rate()==600);
    const auto stats=h.rangeStats(origin,origin+5000);
    CHECK(stats.size()==2 && stats[0].samples==4 && stats[0].gaps==2 &&
          stats[0].minimum=="10" && stats[0].maximum=="13" &&
          stats[0].p95=="13" && stats[0].p99=="13");
    CHECK(stats[1].samples==3 && stats[1].gaps==3 &&
          stats[1].minimum=="0" && stats[1].maximum=="0" &&
          stats[1].p95=="0" && stats[1].p99=="0");
    const auto t=h.traces(h.lastUs(),10,100);
    CHECK(t[0].points.size()==5 && std::isnan(t[0].points[3].value));
    CHECK(t[1].points.size()==5 && std::isnan(t[1].points[1].value) &&
          std::isnan(t[1].points[3].value) && std::isfinite(t[1].points.last().value));
    h.configure(2,100,{7,0},0);
    CHECK(h.ingest(batch(1,2,{{5,base+6*ms,90,0,{99,0}}}))); // in flight, ignored
    CHECK(h.samples()==0 && h.lastUs()==origin+5000 && h.missed()==0 && h.spanPeakNs()==0);
    CHECK(h.ingest(batch(2,2,{{1,base+6*ms,25,0,{1,14}}},false,100)));
    const QStringList absent{"—","13"},current{"1","14"};
    CHECK(h.readings(origin+5000)==absent && h.readings(h.lastUs())==current);
    const auto after=h.traces(h.lastUs(),10,100);
    CHECK(after[0].name=="flag" && after[0].points.size()==1);
    const auto &old=after[1].points;
    CHECK(old.size()==7 && std::isnan(old[5].value) && old.last().exact=="14");
    return true;
}

bool adjacentGaps() {
    FastHistory h;
    CHECK(h.catalog(catalog()) && h.configure(1,100,{0},0));
    CHECK(h.ingest(batch(1,1,{{1,base,1,0,{20}},{2,base+1000,1,1,{21}}},false,100)));
    const auto first=h.traces(h.lastUs(),5,1).first().points;
    CHECK(first.size()==3 && first[0].exact=="20" && std::isnan(first[1].value));
    CHECK(first[1].us==origin && first[2].us==origin+1 && first[2].exact=="21");
    // A revision boundary can also fall within a single displayed microsecond.
    CHECK(h.configure(2,100,{0},0));
    CHECK(h.ingest(batch(2,1,{{1,base+1100,1,0,{22}}},false,100)));
    const auto next=h.traces(h.lastUs(),5,1).first().points;
    CHECK(next.size()==5 && std::isnan(next[3].value) && next.last().exact=="22");
    CHECK(next[2].us==next[3].us && next[3].us==next.last().us);
    CHECK(h.readings(h.lastUs())==QStringList{"22"});
    return true;
}

bool lowFrequency() {
    FastHistory live,fixed;
    CHECK(live.catalog(catalog()) && fixed.catalog(catalog()));
    CHECK(live.configure(1,1000000,{0},0) && fixed.configure(1,1000000,{0},65));
    FastHistory paused;
    for (quint64 i=0;i<65;++i) {
        const FastRecord row{i+1,base+1000*ms*i,2,0,{i}};
        CHECK(live.ingest(batch(1,1,{row},false,1000000)));
        CHECK(fixed.ingest(batch(1,1,{row},i==64,1000000)));
        if (i==61) paused=live;
    }
    CHECK(live.samples()==65 && live.rate()==1 && live.firstUs()==origin+4000000);
    CHECK(live.lastUs()-live.firstUs()==60000000 && paused.firstUs()==origin+1000000);
    qint64 snap=0;
    CHECK(live.readings(origin,&snap)==QStringList{"4"} && snap==live.firstUs());
    CHECK(paused.readings(origin,&snap)==QStringList{"1"} && snap==paused.firstUs());
    const auto visible=live.traces(live.lastUs(),120000,500).first().points;
    CHECK(visible.size()==61 && visible.first().exact=="4" && visible.last().exact=="64");
    CHECK(fixed.complete() && fixed.samples()==65 && fixed.firstUs()==origin);
    CHECK(fixed.traces(fixed.lastUs(),120000,500).first().points.size()==65);
    CHECK(live.configure(2,1000,{0},1) && live.firstUs()==0);
    CHECK(live.ingest(batch(2,1,{{1,base,1,0,{77}}},true)));
    CHECK(live.readings(origin)==QStringList{"77"} && live.firstUs()==origin);
    return true;
}

bool invalidStreams() {
    FastHistory h;
    CHECK(h.catalog(catalog()));
    CHECK(!h.configure(0,1000,{0},0) && !h.configure(1,99,{0},0));
    CHECK(!h.configure(1,1000001,{0},0) && !h.configure(1,1000,{0},-1));
    CHECK(!h.configure(1,1000,{0},600001) && !h.configure(1,1000,{},1));
    CHECK(!h.configure(1,1000,{-1},0) && !h.configure(1,1000,{8},0));
    CHECK(!h.configure(1,1000,{1,1},0) && h.selected().isEmpty());
    CHECK(h.configure(1,1000,{4,5,6,2,7},0));
    CHECK(!h.configure(1,1000,{0},0) && !h.configure(2,1000,{0,0},0));
    CHECK(h.selected().size()==5);
    const FastRecord first{1,base,1,0,{0xff,0xffff,0xffffffff,0,1}};
    for (const auto [slot,shift]:{std::pair{0,8},{1,16},{2,32},{3,32},{4,8}}) {
        FastRecord second{2,base+ms,1,0,{}};
        second.raw[slot]=quint64(1)<<shift;
        CHECK(!h.ingest(batch(1,5,{first,second})));
        CHECK(!h.samples() && !h.firstUs());
    }
    CHECK(h.ingest(batch(1,5,{first})));
    CHECK(h.configure(2,1000,{},0)); // stop the stream
    CHECK(!h.ingest(batch(1,5,{first},false,0)));
    CHECK(h.ingest(batch(1,5,{first})) && !h.samples());
    CHECK(!h.ingest(batch(2,1,{first})));
    return true;
}

bool freeze() {
    FastHistory live;
    CHECK(live.catalog(catalog()));
    live.configure(1,1000,{0},0);
    const auto add=[&](quint32 first,quint32 count) {
        auto packet=header(1,1000,1,count,false);
        for (quint64 seq=first;seq<first+count;++seq) {
            append(packet,seq);
            append(packet,base+seq*ms);
            append(packet,quint32(8));
            append(packet,quint32(0));
            append(packet,seq);
        }
        return live.ingest(packet);
    };
    CHECK(add(1,256) && add(257,255));
    const auto paused=live; // share the partial tail, then fill it and start the next block
    CHECK(add(512,2));
    CHECK(paused.samples()==511 && paused.lastUs()==origin+511000 && live.samples()==513);
    CHECK(paused.readings(live.lastUs())==QStringList{"511"});
    CHECK(paused.traces(live.lastUs(),2,100).first().points.size()==1);
    qint64 snap=-1;
    CHECK(live.readings(origin+512300,&snap)==QStringList{"512"} && snap==origin+512000);
    CHECK(live.readings(origin+512600,&snap)==QStringList{"513"} && snap==origin+513000);
    CHECK(live.ingest(batch(1,1,{{514,base+61000*ms,10,60486,{514}}})));
    CHECK(live.firstUs()>origin+512000 && paused.firstUs()==origin+1000);
    CHECK(paused.readings(origin+3000)==QStringList{"3"});
    return true;
}

bool validityAndCompletion() {
    FastHistory h;
    CHECK(h.catalog(catalog()));
    h.configure(1,1000,{0},3);
    const auto valid=batch(1,1,{{1,base,50,0,{7}},{2,base+ms,5,0,{8}}});
    CHECK(!h.ingest(valid.chopped(1)) && !h.ingest(valid+'x'));
    // Reject a malformed second row before committing the valid first row.
    CHECK(!h.ingest(batch(1,1,{{1,base,50,0,{7}},{3,base+ms,5,0,{8}}})));
    CHECK(!h.ingest(batch(1,1,{{1,base,50,0,{7}},{2,base,5,0,{8}}})));
    CHECK(!h.ingest(batch(1,1,{{1,0,5,0,{7}}})));
    CHECK(!h.ingest(batch(1,1,{{1,top,5,0,{7}}})));
    CHECK(!h.ingest(batch(1,2,{{1,base,5,0,{7,8}}})));
    for (const auto [offset,value]:{std::pair{0,0}, {4,0}, {4,2}, {8,10}, {12,9},
                                    {16,0}, {16,257}, {20,1}, {20,2}}) {
        auto broken=valid;
        qToLittleEndian(quint32(value),broken.data()+offset);
        CHECK(!h.ingest(broken));
    }
    CHECK(h.samples()==0 && h.firstUs()==0 && h.lastUs()==0 && !h.complete() && !h.spanPeakNs());
    CHECK(h.ingest(valid) && h.samples()==2 && !h.complete());
    CHECK(!h.ingest(batch(1,1,{{3,base+2*ms,9,0,{9}}}))); // missing terminal flag
    CHECK(!h.ingest(batch(1,1,{{3,base+2*ms,9,0,{9}},{4,base+3*ms,9,0,{10}}},true)));
    CHECK(h.ingest(batch(1,1,{{3,base+2*ms,9,0,{9}}},true)));
    CHECK(h.complete() && h.samples()==3 && h.readings(h.lastUs())==QStringList{"9"});
    CHECK(!h.ingest(batch(1,1,{{4,base+3*ms,9,0,{10}}})));
    h.configure(2,1000,{0},0);
    CHECK(!h.complete() && h.samples()==0 && h.readings(origin).empty() && h.lastUs()==0);
    CHECK(h.ingest(batch(2,1,{{1,base,10,0,{22}}})));
    h.configure(3,1000,{0},1);
    CHECK(h.firstUs()==0 && h.ingest(batch(3,1,{{1,base,10,0,{23}}},true)) && h.complete());
    return true;
}
} // namespace

int main() {
    return numeric() && gapsAndRevision() && adjacentGaps() && freeze() && lowFrequency() &&
           invalidStreams() && validityAndCompletion() ? 0 : 1;
}
