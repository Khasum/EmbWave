#include "point_history.h"
#include "ssh_transport.h"
#include <QJsonArray>
#include <QDebug>
using namespace monitor;

#define CHECK(expr) do {if(!(expr)) {qCritical("point history check failed at line %d",__LINE__);return 1;}}while(false)

int main() {
    auto frame=[](QString hits,QJsonArray rows=QJsonArray{},QString reported="0"){
        return QJsonObject{{"hits",hits},{"events",rows},{"lost",reported},{"throttle","0"}};
    };
    PointHistory h(10);
    const auto first=QJsonArray{"9007199254740993",3};
    CHECK(h.append(frame("30",{first,first, QJsonArray{"9007199254740994",7}}),false));
    CHECK(h.received()==3 && h.filtered()==27 && h.missing()==0);
    CHECK(h.events()[1].delta==0 && h.events()[2].delta==1);
    CHECK(!h.append(frame("29"),false));
    CHECK(!h.append(frame("50",{QJsonArray{"9007199254740995",0},first}),false));
    CHECK(!h.append(frame("50",{QJsonArray{"9007199254740995",-1}}),false));
    CHECK(!h.append(frame("50",{QJsonArray{42,1}}),false));
    CHECK(!h.append(frame("-1"),false));
    CHECK(h.received()==3 && h.hits()==30);
    CHECK(h.append(frame("1000",{},"7"),false));
    CHECK(h.missing()==7);
    auto terminal=frame("1000",{},"7");
    terminal.remove("events");
    CHECK(h.append(terminal,true) && h.filtered()==900 && h.missing()==97);
    CHECK(!h.append(terminal,true));

    PointHistory loss;
    CHECK(loss.append(frame("20000",{first}),false) && loss.missing()==0);
    CHECK(loss.append(frame("20000"),true) && loss.missing()==19999);
    PointHistory full;
    for(int b=0;b<66;++b) {
        QJsonArray rows;
        for(int i=0;i<256;++i) rows.append(QJsonArray{QString::number(b*256+i+1),i});
        CHECK(full.append(frame(QString::number((b+1)*256),rows),false));
    }
    CHECK(full.events().size()==PointHistory::capacity && full.events().front().ordinal==513);
    CHECK(full.origin()==1 && full.received()==16896 && full.missing()==0);
    CHECK(full.append(frame("16896"),true));
    QJsonObject field{{"id",0},{"name","frame_id"},{"type","uint64_t"},{"location","x2"},
                      {"kind","u"},{"bytes",8},{"reason",""}};
    auto unsupported=field;
    unsupported["id"]=1;
    unsupported["name"]="echoes";
    unsupported["reason"]="array";
    unsupported["bytes"]=0;
    QJsonObject catalog{{"type","locals"},{"note",""},{"fields",QJsonArray{field,unsupported}}};
    QList<PointField> fields;
    QString note;
    CHECK(parsePointFields(catalog,fields,note));
    CHECK(fields.size()==2 && fields[0].name=="frame_id" && !fields[1].reason.isEmpty());
    catalog["fields"]=QJsonArray{field,field};
    CHECK(!parsePointFields(catalog,fields,note) && fields.size()==2);
    field["bytes"]=9;
    catalog["fields"]=QJsonArray{field};
    CHECK(!parsePointFields(catalog,fields,note));
    PointHistory locals(1,3);
    const QJsonArray sameTick{"9007199254740993",1,QJsonArray{"18446744073709551615","-9223372036854775808",QJsonValue::Null}};
    const QJsonArray second{"9007199254740993",1,QJsonArray{"9007199254740993","-4","1.25e-6"}};
    CHECK(locals.append(frame("2",{sameTick,second}),false));
    CHECK(locals.received()==2 && locals.events().back().delta==0);
    CHECK(locals.events()[0].values[0]=="18446744073709551615");
    CHECK(locals.events()[0].values[1]=="-9223372036854775808");
    CHECK(locals.events()[0].values[2].isNull() && locals.events()[1].values[2]=="1.25e-6");
    CHECK(!locals.append(frame("3",{first}),false));
    for (const auto &bad:QList<QJsonArray>{{"1","2"},{"1",0,"3"},{"","2","3"},
                                         {"NaN","2","3"},{"1","Inf","3"},{"1",true,"3"}}) {
        CHECK(!locals.append(frame("4",{second,QJsonArray{"9007199254740993",1,bad}}),false));
        CHECK(locals.received()==2);
    }
    CHECK(!PointHistory(1,9).append(frame("0"),false));
    CHECK(!PointHistory().append(frame("1",{second}),false));
    CHECK(locals.append(frame("2"),true));
    SshConfig c;
    c.point=true;c.watchPid=101;c.watchStart=129;
    c.watchBoot="00000000-0000-0000-0000-000000000001";
    CHECK(ssh_detail::deployment(c).command.contains("--point 101 129 "));
    c.watchInfo=true;
    try {ssh_detail::deployment(c);return 1;} catch(const SshResult&) {}
    return 0;
}
