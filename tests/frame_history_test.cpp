#include "frame_history.h"

#include <QDebug>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do {if (!(x)) {std::fprintf(stderr,"frame assertion at %d: %s\n",__LINE__,#x);return 1;}} while(false)

int main() {
    FrameHistory h;
    const QList<FrameLane> stages{{"A",0},{"B",1},{"C",0},{"D",0}};
    CHECK(!h.reset({{"A",0}}));
    CHECK(!h.reset({{"A",0},{"A",1}}));
    CHECK(!h.reset({{"A",0},{"B",-1}}));
    CHECK(!h.reset({{"A",0},{"B",8}}));
    CHECK(!h.reset({{"A",0,1},{"B",0}}));
    CHECK(!h.reset({{"A",0,1},{"B",0,0}}));
    CHECK(h.reset(stages));
    auto add=[&](const QString &tag,quint64 order,quint64 ns,const QStringList &values){
        h.append(tag,{order,ns,0,3,values});
        return h.locate(tag,order);
    };

    // T07: D arrives before A. B has a different capture-field order.
    // The clock is large enough that converting to double would lose 1 ns.
    constexpr quint64 zero=9007199254740993ULL;
    const auto id=add("D",1,zero+133000,{"18426"});
    CHECK(id && h.find(id)->missing());
    CHECK(add("B",1,zero+32000,{"42","18426"})==id);
    CHECK(add("A",1,zero,{"18426"})==id);
    const auto *row=h.find(id);
    CHECK(row && row->reordered && row->missing() && !row->complete());
    CHECK(row->duration(0,1)==32000 && row->duration(0,3)==133000);
    CHECK(!row->duration(1,2) && !row->duration(2,3));
    CHECK(add("C",1,zero+118000,{"18426"})==id);
    CHECK(row->complete() && row->duration(1,2)==86000 && row->duration(2,3)==15000);
    CHECK(row->duration(0,0)==0 && row->duration(0,2)==118000);
    CHECK(!row->duration(-1,3) && !row->duration(0,4) && !row->duration(2,1));
    CHECK(row->firstNs==zero && row->lastNs==zero+133000);

    // Identical timestamp and ordinal replay vs a second distinct hit.
    CHECK(add("C",1,zero+118000,{"18426"})==id && row->complete());
    CHECK(add("C",2,zero+118000,{"18426"})==id);
    CHECK(row->ambiguous() && !row->complete() && row->hits.at(2).size()==2);
    CHECK(row->hits.at(2).at(1).ordinal==2 && !row->duration(1,2) && !row->duration(2,3));
    CHECK(row->duration(0,1)==32000 && row->duration(0,3)==133000);

    const auto partial=add("B",2,zero+201000,{"0","18427"});
    CHECK(add("C",3,zero+201001,{"18427"})==partial);
    CHECK(h.find(partial)->missing() && h.find(partial)->duration(1,2)==1);
    CHECK(!h.find(partial)->duration(0,3));
    const auto reverse=add("A",2,zero+305000,{"18428"});
    CHECK(add("B",3,zero+300000,{"0","18428"})==reverse);
    CHECK(h.find(reverse)->reversed() && !h.find(reverse)->duration(0,1));
    CHECK(h.recent()==QList<quint64>({reverse,partial,id}));
    CHECK(h.recent(1).first()==reverse && h.recent(0).isEmpty());

    // Separate ordered stages, coincident timestamps, and exact 64-bit IDs.
    CHECK(h.reset({{"B",0},{"A",0}}));
    CHECK(h.recent().isEmpty() && !h.find(id) && !h.locate("C",2));
    const auto big=add("A",1,zero,{"9007199254740992"});
    const auto next=add("B",1,zero,{"9007199254740993"});
    CHECK(big && next && big!=next && !h.find(id));
    CHECK(add("A",2,zero,{"9007199254740993"})==next);
    CHECK(h.find(next)->complete() && h.find(next)->duration(0,1)==0);
    CHECK(add("B",2,zero+1,{"9007199254740992"})==big);
    CHECK(h.find(big)->reversed() && !h.find(big)->complete());
    CHECK(add("A",3,zero+1,{"18446744073709551615"}));
    CHECK(add("A",4,zero+2,{"-9223372036854775808"}));
    quint64 n=4;
    for (const auto &value:QStringList{QString{},"","1.0"," 1","1e3","-0","01","+1",
                                      "18446744073709551616","-9223372036854775809"}) {
        ++n;
        CHECK(!add("A",n,zero+n,{value}));
    }
    CHECK(h.invalid()==10 && !add("C",1,zero,{"1"}) && !h.locate("C",1));

    // Reuse after wrap needs an explicit generation. No time-nearest guess.
    CHECK(h.reset({{"A",0,1},{"B",1,0}}));
    const auto before=add("A",1,100,{"0","7"});
    const auto last=add("A",2,200,{"255","7"});
    const auto after=add("A",3,300,{"0","8"});
    CHECK(before && after && before!=after && last!=after);
    CHECK(add("B",1,350,{"8","0"})==after && h.find(after)->duration(0,1)==50);
    CHECK(!h.find(before)->duration(0,1));
    CHECK(!add("B",2,360,{"","0"}) && !add("B",3,370,{"8"}));
    CHECK(h.invalid()==2 && h.find(after)->qualifier=="8");

    // Device order, not delivery order, determines which rows expire.
    CHECK(h.reset({{"A",0},{"B",0}}));
    const auto early=add("B",1,100,{"0"});
    for (int j=1;j<=FrameHistory::capacity;++j)
        add("A",j,100+j,{QString::number(j)});
    CHECK(!h.find(early) && !h.locate("B",1) && h.evicted()==1);
    CHECK(h.recent().size()==FrameHistory::capacity);
    CHECK(!add("B",2,100,{"0"}) && h.recent().size()==FrameHistory::capacity);
    CHECK(add("B",3,102,{"1"})==h.locate("A",1));
    CHECK(h.find(h.locate("A",1))->duration(0,1)==1);
    CHECK(h.reset(h.lanes()) && !h.invalid() && !h.evicted());
    const auto stale=add("A",1,1,{"101"});
    CHECK(add("B",1,2,{"101"})==stale);
    const auto cap=PointHistory::capacity;
    add("A",cap+1,cap+1,{"102"});
    CHECK(!h.find(stale) && !h.locate("B",1) && h.evicted()==1);
    const auto constant=add("B",2,4,{"7"});
    for (quint64 j=3;j<=cap+2;++j) CHECK(add("B",j,j+2,{"7"})==constant);
    CHECK(!h.locate("B",2) && h.locate("B",cap+2)==constant);
    CHECK(h.find(constant)->ambiguous() && h.find(constant)->firstNs==5);
    CHECK(h.find(constant)->hits.at(1).size()==int(cap));
    // M12.1 exposes a bounded chronological snapshot independently from
    // recent(), which is newest-first for list navigation.
    CHECK(h.reset({{"A",0},{"B",0}}));
    const auto f1=add("A",1,100,{"1"});
    const auto f3=add("A",3,300,{"3"});
    const auto f2=add("B",2,200,{"2"});
    const auto all=h.window();
    CHECK(all.size()==3 && all.at(0).id==f1 && all.at(1).id==f2 && all.at(2).id==f3);
    CHECK(h.window(101,299).size()==1 && h.window(101,299).first().id==f2);
    CHECK(h.window(0,200).size()==2 && h.window(0,200).last().id==f2);
    CHECK(h.window(0,0,2).size()==2 && h.window(0,0,2).first().id==f2);
    CHECK(h.window(301).isEmpty() && h.window(0,99).isEmpty());
    CHECK(h.reset() && h.lanes().isEmpty() && !h.locate("A",1));
    return 0;
}
