#include "recording.h"
#include "replay_dialog.h"

#include <QApplication>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QTemporaryDir>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"replay UI assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path=dir.filePath("ui.ewr");
    QString error;
    RecordingWriter writer;
    CHECK(writer.open(path,QJsonObject{{"sessionId","ui-test"},{"arch","x86_64"}},error));
    CHECK(writer.append(RecordingKind::Snapshot,1,100,"snapshot",error));
    CHECK(writer.append(RecordingKind::Gap,2,0,"gap",error));
    CHECK(writer.close(error));
    ReplayDialog dialog(path);
    auto *table=dialog.findChild<QTableWidget *>();
    auto *details=dialog.findChild<QPlainTextEdit *>();
    CHECK(table && table->rowCount()==2 && table->columnCount()==5 && details);
    dialog.show();
    app.processEvents();
    CHECK(details->toPlainText().contains("截至当前块"));
    return 0;
}
