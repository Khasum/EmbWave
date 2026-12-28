#include "source_index.h"
#include "source_view.h"

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <algorithm>
#include <atomic>

using namespace monitor;
#define CHECK(expr) do { if (!(expr)) { qCritical()<<#expr<<"failed at"<<__LINE__; return 1; } } while(false)

namespace {

const QByteArray contents="// frame\nint process(int n) {\n    return n*2;\n}\n";
const QString path="/work/radar project/src/demo.cpp";
const QByteArray lines=R"(
CU: ./src/demo.cpp:
File name                  Line number    Starting address    View    Stmt
demo.cpp                         2            0x401000              x
demo.cpp                         2            0x401004       1      x
demo.cpp                         2            0x401004       2
demo.cpp                         3            0x401008              x
demo.cpp                         -            0x401010
/usr/include/c++/13/bits/foo.h:
foo.h                          476            0x401014              x
foo.h                            -            0x401018
)";
const QByteArray units=R"(
  Compilation Unit @ offset 0:
 <0><b>: Abbrev Number: 1 (DW_TAG_compile_unit)
   <11>   DW_AT_name         : (line_strp) (offset: 0): src/demo.cpp
   <15>   DW_AT_comp_dir     : (line_strp) (offset: 0x12): /work/radar project
)";
const QByteArray segment="  LOAD  0x001000  0x00401000   0x00401000  0x000011  0x000020 R E 0x1000";
const QByteArray assembly=R"(
0000000000401000 <process(int)>:
   401000:  push    %rbp
   401004:  mov     %rsp,%rbp
   401008:  add     %edi,%edi
   40100c:  ret
   401010:  nop
   401014:  ret
)";

QByteArray raw()
{
    auto hash=QCryptographicHash::hash(contents,QCryptographicHash::Md5);
    std::reverse(hash.begin(),hash.end());
    return QByteArray(" The Directory Table (offset 0x22, lines 1, columns 1):\n"
                      "  Entry Name\n  0 (line_strp) (offset: 0): /work/radar project/src\n\n"
                      " The File Name Table (offset 0x2e, lines 1, columns 3):\n"
                      " Entry Dir MD5 Name\n 0  (udata)  0  (data16) 0x")+hash.toHex()+
           " (line_strp) (offset: 0xb): demo.cpp\n\n";
}

SourceReply mock(const SourceRequest &r)
{
    switch (r.op) {
    case SourceOp::DecodedLines: return {lines,{}};
    case SourceOp::RawLines: return {raw(),{}};
    case SourceOp::Units: return {units,{}};
    case SourceOp::Segments: return {segment,{}};
    case SourceOp::Disassembly: return {assembly,{}};
    case SourceOp::ReadFile:
        if (r.root=="/target" && r.path=="/target/src/demo.cpp") return {contents,{}};
        return {{},"wrong root"};
    case SourceOp::Digest: return {QCryptographicHash::hash(contents,QCryptographicHash::Sha256).toHex(),{}};
    }
    return {{},"unexpected operation"};
}

} // namespace

int main(int argc,char **argv)
{
    QApplication app(argc,argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,tmp.path());

    const auto index=source::parse({lines,assembly,units,raw(),segment});
    CHECK(index.files.size()==2 && index.firstFile==path);
    CHECK(index.md5.value(path)==QCryptographicHash::hash(contents,QCryptographicHash::Md5));
    CHECK(index.code.value(0x40100c).lines.first().number==3);
    CHECK(index.code.value(0x401010).lines.isEmpty()); // End of sequence.
    CHECK(index.code.value(0x401004).fileOffset==0x1004);
    CHECK(!index.code.value(0x401014).fileOffset);
    CHECK(index.files.value(path).value(2)==QList<quint64>({0x401000,0x401004}));
    CHECK(source::relative(path,"/work/radar project")=="src/demo.cpp");
    CHECK(source::relative(path,"/work/radar").isEmpty());
    CHECK(source::relative("/work/project/../escape","/work/project").isEmpty());
    CHECK(source::relative("//host/share/file","/").isEmpty());
    CHECK(source::localPath(tmp.path(),"../demo.cpp").isEmpty());
    CHECK(source::localPath(tmp.path(),"D:/demo.cpp").isEmpty());
    CHECK(source::localPath(tmp.path(),"a\\..\\..\\bad").isEmpty());
    CHECK(source::parse({}).files.isEmpty());
    // Optional validation against real GNU binutils output for watch_signals.cpp.
    const QString dumps=qEnvironmentVariable("EMBWAVE_SOURCE_DUMPS");
    if (!dumps.isEmpty()) {
        const auto bytes=[&](const QString &file){
            QFile f(QDir(dumps).filePath(file));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const auto actual=source::parse({bytes("decoded"),bytes("disassembly"),bytes("units"),
                                         bytes("raw"),bytes("segments")});
        CHECK(actual.firstFile.startsWith('/') && actual.firstFile.endsWith("/watch_signals.cpp"));
        CHECK(actual.files.value(actual.firstFile).size()>6);
        const int line=actual.files.value(actual.firstFile).firstKey();
        const auto pc=actual.files.value(actual.firstFile).value(line).first();
        CHECK(actual.code.contains(pc) && actual.code.value(pc).fileOffset.has_value());
        CHECK(actual.code.value(pc).lines.contains(source::Line{actual.firstFile,line}));
        qInfo()<<"GNU binutils"<<actual.firstFile<<line<<pc<<actual.code.value(pc).text;
    }

    CHECK(QDir(tmp.path()).mkpath("src"));
    QFile input(tmp.filePath("src/demo.cpp"));
    CHECK(input.open(QIODevice::WriteOnly));
    CHECK(input.write(contents)==contents.size());
    input.close();

    SourceView view;
    view.resize(850,510);
    view.show();
    auto *mapping=view.findChild<QPushButton*>("sourceMapping");
    auto *code=view.findChild<QPlainTextEdit*>("sourceCode");
    auto *options=view.findChild<QComboBox*>("sourceCandidates");
    auto *asmRows=view.findChild<QTreeWidget*>("sourceAssembly");
    auto *status=view.findChild<QLabel*>("sourceStatus");
    auto *badge=view.findChild<QLabel*>("sourceVerification");
    auto *search=view.findChild<QLineEdit*>("sourceSearch");
    auto *open=view.findChild<QPushButton*>("sourceExternal");
    auto *reload=view.findChild<QPushButton*>("sourceReload");
    auto *mark=view.findChild<QPushButton*>("sourceSetPoint");
    auto *gutter=view.findChild<QWidget*>("sourceGutter");
    CHECK(mapping && code && options && asmRows && status && badge && search && open && reload);
    CHECK(mark && gutter && !mark->isEnabled());
    QList<SourcePoint> requests;
    view.pointRequested=[&](const SourcePoint &p) {
        requests.append(p);
        view.setPoint(p,false);
    };
    auto diamond=[&](int line) {
        QTextCursor at(code->document()->findBlockByNumber(line-1));
        QTest::mouseClick(gutter,Qt::LeftButton,{},QPoint(9,code->cursorRect(at).center().y()));
    };
    auto configure=[&](bool ssh){
        bool ok=false;
        QTimer::singleShot(0,&view,[&]{
            auto *dialog=view.findChild<QDialog*>("sourceMappingDialog");
            if (!dialog) return;
            dialog->findChild<QComboBox*>("sourceMode")->setCurrentIndex(ssh);
            dialog->findChild<QLineEdit*>("sourceBuildRoot")->setText("/work/radar project");
            dialog->findChild<QLineEdit*>("sourceLocalRoot")->setText(tmp.path());
            dialog->findChild<QLineEdit*>("sourceRemoteRoot")->setText("/target");
            auto *apply=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
            ok=apply->isEnabled();
            if (ok) apply->click();
            else dialog->reject();
        });
        mapping->click();
        return ok;
    };
    view.setTarget("/target/app","/target/app.debug","a100",mock,"device-1");
    CHECK(QTest::qWaitFor([&]{return mapping->isEnabled();}));
    CHECK(code->toPlainText().isEmpty() && !open->isEnabled() && !mark->isEnabled());
    CHECK(configure(false));
    CHECK(QTest::qWaitFor([&]{return code->toPlainText()==QString::fromUtf8(contents);}));
    CHECK(code->isReadOnly() && badge->text().contains("已验证"));
    CHECK(options->count()==3 && !options->currentData().isValid());
    CHECK(!mark->isEnabled());
    diamond(2);
    CHECK(requests.isEmpty() && !mark->isEnabled());
    CHECK(view.findChild<QPushButton*>("sourceShowAsm")->isChecked());
    CHECK(asmRows->topLevelItemCount()==2);
    asmRows->itemDoubleClicked(asmRows->topLevelItem(0),1);
    CHECK(requests.isEmpty() && mark->isEnabled());
    code->moveCursor(QTextCursor::Right);
    CHECK(options->currentData().toULongLong()==0x401000 && mark->isEnabled());
    mark->click();
    CHECK(requests.size()==1);
    const auto first=requests.first();
    CHECK(first.line==2 && first.path==path && first.pc==0x401000 && first.offset==0x1000);
    CHECK(first.verified && first.instruction.contains("push") && view.canArm(first));
    CHECK(mark->text().contains("已选"));
    view.setPoint(first,true);
    CHECK(!mark->isEnabled() && mark->text().contains("采集中"));
    diamond(3);
    CHECK(requests.size()==1 && !mark->isEnabled());
    view.setPoint(first,false);
    diamond(3);
    CHECK(requests.size()==2 && requests.last().line==3 && requests.last().offset==0x1008);
    CHECK(!view.canArm(first) && view.canArm(requests.last()));
    CHECK(asmRows->topLevelItemCount()==6);
    auto *item=asmRows->topLevelItem(3);
    CHECK(item->text(1)=="0x100c");
    asmRows->itemDoubleClicked(item,1);
    CHECK(code->textCursor().blockNumber()==2);
    search->setText(":1");
    QTest::keyClick(search,Qt::Key_Return);
    CHECK(status->text().contains("无指令映射") && !mark->isEnabled() && view.canArm(requests.last()));
    CHECK(input.open(QIODevice::Append));
    input.write("// updated");
    input.close();
    CHECK(!view.canArm(requests.last()));
    reload->click();
    CHECK(QTest::qWaitFor([&]{return badge->text().contains("不一致");}));
    CHECK(!open->isEnabled() && asmRows->topLevelItemCount()==0 && !mark->isEnabled());
    diamond(3);
    CHECK(requests.size()==2);
    CHECK(configure(true));
    CHECK(QTest::qWaitFor([&]{return badge->text().contains("已验证");}));
    CHECK(code->toPlainText()==QString::fromUtf8(contents));
    CHECK(!mark->isEnabled() && !view.canArm(requests.last()));
    options->setCurrentIndex(2);
    CHECK(mark->isEnabled());
    mark->click();
    CHECK(requests.size()==3 && requests.last().pc==0x401004 && view.canArm(requests.last()));
    auto screen=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    if (!screen.isEmpty()) CHECK(view.grab().save(QDir(screen).filePath("source-view.png")));

    view.setTarget("/target/app",{},"a100",mock,"device-2");
    CHECK(!view.canArm(requests.last()) && !mark->isEnabled());
    CHECK(QTest::qWaitFor([&]{return mapping->isEnabled();}));
    CHECK(!open->isEnabled() && code->toPlainText().isEmpty());
    view.setTarget("/target/app",{},"a100",mock,"device-1");
    CHECK(QTest::qWaitFor([&]{return open->isEnabled();}));
    CHECK(code->toPlainText()==QString::fromUtf8(contents));
    // Neither the ELF ID nor agreement between the two source trees is
    // proof that the compiler consumed this version when a checksum is absent.
    std::atomic<int> metadataCalls=0;
    view.setTarget("/target/app","/target/other.debug","aa111111",[&](const SourceRequest &r){
        if (r.op!=SourceOp::Digest && r.op!=SourceOp::ReadFile) {
            if (r.buildId=="aa111111") ++metadataCalls;
        }
        if (r.op==SourceOp::RawLines) return SourceReply{};
        return mock(r);
    },"device-1");
    CHECK(QTest::qWaitFor([&]{return mapping->isEnabled();}));
    CHECK(metadataCalls==5);
    CHECK(configure(false));
    CHECK(QTest::qWaitFor([&]{return badge->text().contains("本地与远端源码不一致");}));
    CHECK(!open->isEnabled());
    CHECK(input.open(QIODevice::WriteOnly|QIODevice::Truncate));
    CHECK(input.write(contents)==contents.size());
    input.close();
    reload->click();
    CHECK(QTest::qWaitFor([&]{return badge->text().contains("两端一致 · 构建未验证");}));
    CHECK(open->isEnabled());
    diamond(3);
    CHECK(requests.size()==4 && !requests.last().verified && status->text().contains("未验证"));
    CHECK(view.canArm(requests.last()));
    view.setPoint({},false);
    CHECK(!view.canArm(requests.last()));
    // Unverified remote files may change even without a local file watcher.
    std::atomic<bool> remoteChanged=false;
    view.setTarget("/target/app",{},"aaaabbbb",[&](const SourceRequest &r){
        if (r.op==SourceOp::RawLines) return SourceReply{};
        if (r.op==SourceOp::ReadFile && remoteChanged.load()) return SourceReply{contents+"// changed",{}};
        return mock(r);
    },"device-1");
    CHECK(QTest::qWaitFor([&]{return mapping->isEnabled();}));
    CHECK(configure(true));
    CHECK(QTest::qWaitFor([&]{return open->isEnabled();}));
    diamond(3);
    CHECK(requests.size()==5 && view.canArm(requests.last()));
    remoteChanged=true;
    reload->click();
    CHECK(QTest::qWaitFor([&]{return code->toPlainText().contains("// changed");}));
    CHECK(!view.canArm(requests.last()));
    view.setTarget("/target/app",{},"a100",[](const SourceRequest &r){
        if (r.op==SourceOp::Segments) return SourceReply{};
        return mock(r);
    },"device-1");
    CHECK(QTest::qWaitFor([&]{return open->isEnabled();}));
    diamond(3);
    CHECK(!mark->isEnabled() && requests.size()==5);
    view.setTarget("/target/app","/target/file.debug","aa222222",[](const SourceRequest &r){
        if (r.op==SourceOp::Segments) return SourceReply{{},"Build ID 不匹配",true};
        return mock(r);
    },"device-1");
    CHECK(QTest::qWaitFor([&]{return status->text().contains("Build ID");}));
    CHECK(!open->isEnabled() && !mapping->isEnabled() && code->toPlainText().isEmpty());
    // Reusing a widget for another connection must not revive an old response.
    std::atomic<int> calls=0;
    view.setTarget("/target/old",{},"old",[&](const SourceRequest &r) {
        ++calls;
        QThread::msleep(180);
        return mock(r);
    });
    CHECK(QTest::qWaitFor([&]{return calls.load()!=0;}));
    view.clearTarget();
    CHECK(QThreadPool::globalInstance()->waitForDone(2000));
    app.processEvents();
    CHECK(calls==1 && !mapping->isEnabled() && code->toPlainText().isEmpty());

    // Two PCs on one line, two threads at a shared PC, and a second source
    // file. Selecting a tag must not silently rebind any other location.
    const auto otherContents=QByteArray("int other() {\n    return 42;\n}\n");
    QFile secondFile(tmp.filePath("src/other.cpp"));
    CHECK(secondFile.open(QIODevice::WriteOnly));
    CHECK(secondFile.write(otherContents)==otherContents.size());
    secondFile.close();
    auto multi=[&](const SourceRequest &r){
        if (r.op==SourceOp::DecodedLines)
            return SourceReply{lines+"/work/radar project/src/other.cpp:\nother.cpp 2 0x401010 x\nother.cpp - 0x401011\n",{}};
        if (r.op==SourceOp::Digest && r.path=="/target/src/other.cpp")
            return SourceReply{QCryptographicHash::hash(otherContents,QCryptographicHash::Sha256).toHex(),{}};
        return mock(r);
    };
    QList<SourceMark> marks;
    view.pointRequested=[&](const SourcePoint &p){
        const auto tag=QString(QChar('A'+int(marks.size())));
        marks.append({p,tag,false});
        view.setPoints(marks,tag,false);
    };
    view.setTarget("/target/app",{},"22eeccff",multi,"device-1");
    CHECK(QTest::qWaitFor([&]{return mapping->isEnabled();}));
    CHECK(configure(false));
    CHECK(QTest::qWaitFor([&]{return open->isEnabled() && options->count()==3;}));
    options->setCurrentIndex(1);
    mark->click();
    options->setCurrentIndex(2);
    mark->click();
    mark->click();
    CHECK(marks.size()==3 && marks[0].point.pc!=marks[1].point.pc && marks[1].point==marks[2].point);
    CHECK(status->text().contains("B、C"));
    const auto a=marks[0].point, b=marks[1].point;
    CHECK(view.canArm(a) && view.canArm(b));
    view.revealPoint(a);
    CHECK(options->currentData().toULongLong()==a.pc);
    auto *files=view.findChild<QTreeWidget*>("sourceFiles");
    CHECK(files);
    const auto rows=files->findItems("other.cpp",Qt::MatchExactly|Qt::MatchRecursive);
    CHECK(rows.size()==1);
    files->setCurrentItem(rows.first());
    CHECK(QTest::qWaitFor([&]{return mark->isEnabled() && code->toPlainText().toUtf8()==otherContents;}));
    mark->click();
    CHECK(marks.size()==4 && marks.last().point.offset==0x1010);
    const auto d=marks.last().point;
    CHECK(view.canArm(a) && view.canArm(b) && view.canArm(d));
    marks[1].active=true;
    view.setPoints(marks,"B",true);
    view.revealPoint(b);
    CHECK(QTest::qWaitFor([&]{return options->currentData().toULongLong()==b.pc;}));
    CHECK(!mark->isEnabled() && status->text().contains("正在采集"));
    diamond(3);
    CHECK(marks.size()==4);
    marks.removeAt(1);
    view.setPoints(marks,"A",false);
    CHECK(view.canArm(b)); // C still owns the same instruction.
    marks.removeAt(1);
    view.setPoints(marks,"A",false);
    CHECK(!view.canArm(b) && view.canArm(a) && view.canArm(d));
    view.revealPoint(d);
    CHECK(QTest::qWaitFor([&]{return options->currentData().toULongLong()==d.pc;}));
    CHECK(input.open(QIODevice::Append));
    input.write("// edited while other.cpp is visible");
    input.close();
    CHECK(!view.canArm(a) && view.canArm(d));
    view.revealPoint(a);
    CHECK(QTest::qWaitFor([&]{return badge->text().contains("不一致");}));
    CHECK(!view.canArm(a) && view.canArm(d) && !mark->isEnabled());
    CHECK(configure(true));
    CHECK(QTest::qWaitFor([&]{return badge->text().contains("已验证");}));
    CHECK(!view.canArm(a) && !view.canArm(d));
    view.clearTarget();
    CHECK(!view.canArm(a) && !view.canArm(d));
    return 0;
}
