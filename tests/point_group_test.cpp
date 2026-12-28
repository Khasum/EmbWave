#include "point_group.h"
#include <QJsonArray>
#include <QDebug>

using namespace monitor;
#define CHECK(x) do {if(!(x)){qCritical("group assertion at %d",__LINE__);return 1;}}while(0)

int main() {
    PointGroup group;
    CHECK(group.nextTag()=="A");
    for (auto key:{"A","B","C"}) {
        auto &p=group.tracks[key];
        p.source.offset=key[0]=='B'?82:70;
        p.catalogued=true;
        p.start="123";
        p.tid=key[0]=='C'?42:41;
    }
    auto &a=group.tracks.at("A");
    auto &b=group.tracks.at("B");
    auto &c=group.tracks.at("C");
    CHECK(group.nextTag()=="D" && group.validate(false).isEmpty());
    CHECK(group.demand().value(41)==2 && group.demand().value(42)==1);
    group.budget[41]={1,false};
    group.budget[42]={2,false};
    CHECK(!group.validate(true).isEmpty());
    b.enabled=false;
    CHECK(group.validate(true).isEmpty());
    c.tid=41;
    CHECK(!group.validate(false).isEmpty());
    c.tid=42;
    a.fields={{0,"frame_id","int","x0",{},"i",4}};
    a.chosen=a.fields;
    CHECK(group.command("abc")=="GROUP abc A:41:123:70:1:0 C:42:123:70:1:-");
    QJsonObject ack{{"tag","A"},{"every",1},{"tid",41},{"pc","512"},{"offset","82"},
                    {"ids",QJsonArray{0}},{"conditionDevice",true}};
    QJsonObject other{{"tag","C"},{"every",1},{"tid",42},{"pc","512"},{"offset","70"}};
    CHECK(!group.acknowledge(ack));
    ack["offset"]="70";
    CHECK(group.acknowledge(ack) && !group.acknowledge(ack));
    CHECK(a.conditionDevice);
    CHECK(!group.begin(1) && !group.running());
    group.interrupt("rollback");
    ack["ids"]=QJsonArray{2};
    CHECK(!group.acknowledge(ack));
    ack["ids"]=QJsonArray{0};
    CHECK(group.acknowledge(other) && group.acknowledge(ack) && group.begin(2));
    CHECK(group.running()==2 && !b.running && c.running);
    QJsonObject msg{{"type","events"},{"tag","A"},{"hits","1"},{"lost","0"},{"throttle","0"},
        {"events",QJsonArray{QJsonArray{"9000000000000001",2,QJsonArray{"3"}}}}};
    CHECK(group.ingest(msg) && a.history.received()==1 && !c.history.received());
    msg["tag"]="C";
    CHECK(!group.ingest(msg));
    msg["events"]=QJsonArray{QJsonArray{"22",0}};
    CHECK(group.ingest(msg));
    msg["tag"]="B";
    CHECK(!group.ingest(msg));
    CHECK(group.ingest({{"type","failed"},{"tag","A"},{"message","retired"}}));
    CHECK(!a.running && c.running && a.error=="retired");
    msg["tag"]="C";msg["type"]="done";msg.remove("events");
    CHECK(group.ingest(msg) && !group.running() && c.history.finished());
    CHECK(!group.ingest(msg));
    CHECK(group.acknowledge(ack));
    group.interrupt("start rejected");
    CHECK(a.history.received()==1 && c.history.received()==1);
    for (int i=3;i<16;++i) group.tracks[group.nextTag()].enabled=false;
    CHECK(group.nextTag().isEmpty());
    return 0;
}
