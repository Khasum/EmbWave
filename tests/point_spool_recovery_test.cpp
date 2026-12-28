#include "point_panel.h"
#include "source_view.h"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QInputDialog>
#include <QLabel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QTabWidget>
#include <QTest>
#include <QTimer>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

using namespace monitor;

namespace {
QByteArray conditionSegment(quint64 ns, const char *value) {
    return QJsonDocument(QJsonObject{
        {"type", "condition-segment"}, {"version", 1},
        {"triggerNs", QString::number(ns)}, {"firstNs", QString::number(ns)},
        {"lastNs", QString::number(ns)}, {"samples", QJsonArray{
            QJsonObject{{"ns", QString::number(ns)}, {"value", value}}}}
    }).toJson(QJsonDocument::Compact);
}

struct FakePointTransport {
    std::atomic<int> discoveries{0};
    std::atomic<int> firstPages{0};
    std::atomic<int> secondPages{0};

    SshResult operator()(const SshConfig &,const SshCallbacks &cb) {
        auto sendFrame=[&](const QJsonObject &obj) {
            return cb.frame(QJsonDocument(obj).toJson(QJsonDocument::Compact),"x86_64");
        };
        if (!sendFrame(QJsonObject{
                {"type", "threads"}, {"buildId", "build"},
                {"threads", QJsonArray{QJsonObject{
                    {"tid", 7}, {"start", "1"}, {"name", "fake-worker"}}}}}))
            return SshResult{SshResult::Fatal,"fake thread frame rejected",{}};
        while (!cb.cancelled()) {
            const auto update=cb.pathUpdate ? cb.pathUpdate() : QByteArray();
            const auto commands=QString::fromUtf8(update).split('\n',Qt::SkipEmptyParts);
            for (const auto &command:commands) {
                if (command.startsWith("LOCALS ")) {
                    if (!sendFrame(QJsonObject{
                            {"type", "locals"}, {"buildId", "build"}, {"offset", "4096"},
                            {"note", "fake locals"},
                            {"fields", QJsonArray{QJsonObject{
                                {"id", 0}, {"name", "value"}, {"type", "uint64_t"},
                                {"location", "register"}, {"reason", ""},
                                {"kind", "u"}, {"bytes", 8}}}}}))
                        return SshResult{SshResult::Fatal,"fake locals frame rejected",{}};
                } else if (command=="CONDITION-SPOOL DISCOVER") {
                    ++discoveries;
                    if (!sendFrame(QJsonObject{
                            {"type", "condition-spool-discover"}, {"ready", true},
                            {"sessions", QJsonArray{QJsonObject{
                                {"sessionNonce", "old-session"}, {"bytes", "200"},
                                {"modifiedNs", "10"}, {"hasRecords", true}}}}}))
                        return SshResult{SshResult::Fatal,"fake discovery frame rejected",{}};
                } else if (command.startsWith("CONDITION-SPOOL GET-SESSION ")) {
                    const auto args=command.split(' ',Qt::SkipEmptyParts);
                    if (args.size()<4 || args.at(2)!="old-session")
                        return SshResult{SshResult::Fatal,"fake historical command malformed",{}};
                    bool ok=false;
                    const auto after=args.at(3).toULongLong(&ok);
                    if (!ok || (after!=0 && after!=1))
                        return SshResult{SshResult::Fatal,"fake historical cursor malformed",{}};
                    const bool first=after==0;
                    if (first) ++firstPages; else ++secondPages;
                    const auto ns=first?100ULL:200ULL;
                    if (!sendFrame(QJsonObject{
                            {"type", "condition-spool-get"}, {"ready", true},
                            {"historical", true}, {"sessionNonce", "old-session"},
                            {"afterOrdinal", QString::number(after)},
                            {"nextOrdinal", QString::number(first?1:2)},
                            {"hasMore", first},
                            {"records", QJsonArray{QJsonObject{
                                {"ordinal", QString::number(first?1:2)},
                                {"timestampNs", QString::number(ns)},
                                {"bytes", conditionSegment(ns,first?"one":"two").size()},
                                {"payload", QString::fromUtf8(conditionSegment(ns,first?"one":"two"))}}}}}))
                        return SshResult{SshResult::Fatal,"fake historical frame rejected",{}};
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return SshResult{SshResult::Stopped,"fake point transport stopped",{}};
    }
};
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    SourceView source;
    QTabWidget right,bottom;
    PointPanel panel(&source,&right,&bottom);
    FakePointTransport fake;
    panel.transport=[&fake](const SshConfig &cfg,const SshCallbacks &cb) {
        return fake(cfg,cb);
    };
    panel.configure=[](SshConfig &cfg) {
        cfg.host="fake";
        cfg.user="test";
        cfg.fingerprint="test";
        cfg.point=true;
        return true;
    };
    QList<QByteArray> recovered;
    panel.conditionalRecoveredSegment=[&](const QByteArray &payload,quint64,QString &) {
        recovered.append(payload);
        return true;
    };
    panel.setTarget("build","fake target");
    source.pointRequested(SourcePoint{"fixture.cpp",10,0x5000,4096,"nop",true});
    auto *discover=right.findChild<QPushButton*>("pointSpoolDiscover");
    if (!discover) { std::fprintf(stderr,"missing discovery button\n"); return 1; }
    if (!QTest::qWaitFor([&]{return discover->isEnabled();},3000)) {
        auto *status=right.findChild<QLabel*>("pointStatus");
        std::fprintf(stderr,"discovery disabled, status=%s\n",
                     qPrintable(status?status->text():QString("missing status")));
        return 1;
    }

    QTimer chooser;
    QObject::connect(&chooser,&QTimer::timeout,&app,[] {
        if (auto *dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
            auto *combo=dialog->findChild<QComboBox*>();
            if (combo) combo->setCurrentIndex(0);
            dialog->done(QDialog::Accepted);
        }
    });
    chooser.start(5);
    discover->click();
    const bool complete=QTest::qWaitFor([&]{return recovered.size()==2;},5000);
    chooser.stop();
    if (!complete || fake.discoveries!=1 || fake.firstPages!=1 || fake.secondPages!=1) {
        std::fprintf(stderr,"pagination incomplete recovered=%lld discover=%d first=%d second=%d\n",
                     static_cast<long long>(recovered.size()),int(fake.discoveries),
                     int(fake.firstPages),int(fake.secondPages));
        return 2;
    }
    if (QJsonDocument::fromJson(recovered.at(0)).object()["triggerNs"].toString()!="100" ||
        QJsonDocument::fromJson(recovered.at(1)).object()["triggerNs"].toString()!="200") {
        std::fprintf(stderr,"unexpected trigger values\n");
        return 3;
    }
    panel.disconnectTarget();
    qInfo("PASS point discovery selection and automatic historical pagination");
    return 0;
}
