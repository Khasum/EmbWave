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
    SshConfig c;
    c.point=true;c.watchPid=101;c.watchStart=129;
    c.watchBoot="00000000-0000-0000-0000-000000000001";
    CHECK(ssh_detail::deployment(c).command.contains("--point 101 129 "));
    c.watchInfo=true;
    try {ssh_detail::deployment(c);return 1;} catch(const SshResult&) {}
    return 0;
}
