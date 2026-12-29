#include "replay_dialog.h"
#include "batch_analysis_dialog.h"
#include "batch_analysis.h"
#include "capture_window.h"
#include "replay_decoder.h"
#include "replay_source.h"
#include "frame_compare_panel.h"
#include "frame_timeline.h"
#include "watch_chart.h"
#include "source_match.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <QDesktopServices>
#include <QDir>
#include <QComboBox>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QSet>

namespace monitor {

struct ReplayDialog::Impl : QObject {
    ReplayDialog *dialog;
    ReplaySource source;
    ReplayDecoder decoder;
    QString path;
    QLabel *status=new QLabel;
    QLabel *metadata=new QLabel;
    QTableWidget *table=new QTableWidget;
    QPlainTextEdit *details=new QPlainTextEdit;
    QTabWidget *analysisTabs=new QTabWidget;
    WatchChart *watchChart=new WatchChart;
    QLabel *watchSummary=new QLabel;
    QLabel *watchCursorSummary=new QLabel;
    QLabel *watchRangeSummary=new QLabel;
    QToolButton *watchVariables=new QToolButton;
    QMenu *watchVariableMenu=nullptr;
    QCheckBox *watchFollowCurrent=new QCheckBox("跟随当前记录");
    QTableWidget *pointTable=new QTableWidget;
    QLabel *pointSummary=new QLabel;
    QTableWidget *sourceTable=new QTableWidget;
    QLabel *sourceSummary=new QLabel;
    FrameTimeline *frameTimeline=new FrameTimeline;
    QLabel *frameSummary=new QLabel;
    QLineEdit *time=new QLineEdit;
    QPushButton *previous=new QPushButton("上一条");
    QPushButton *next=new QPushButton("下一条");
    QPushButton *playPause=new QPushButton("播放");
    QComboBox *playSpeed=new QComboBox;
    QPushButton *latest=new QPushButton("回到最新");
    QPushButton *compare=new QPushButton("双帧对比…");
    QPushButton *batchAnalysis=new QPushButton("批量分析…");
    QPushButton *conditionCapture=new QPushButton("条件窗口…");
    QLineEdit *sourceBuildRoot=new QLineEdit;
    QLineEdit *sourceLocalRoot=new QLineEdit;
    QLabel *sourceVersion=new QLabel;
    QPushButton *sourceAutoMatch=new QPushButton("自动匹配源码");
    QHash<QString,QString> sourceLocalPaths;
    std::unique_ptr<PointGroup> compareGroup;
    qint64 watchCursors[2]={-1,-1};
    int watchWindowMs=10000;
    qint64 watchLockedEndUs=-1;
    QSet<int> watchVisibleIds;
    bool watchVisibilityReady=false;
    QTimer *playTimer=nullptr;
    bool playing=false;

    void openConditionalCapture() {
        const auto group=decoder.pointGroup();
        QStringList tags;
        for (const auto &[tag,track]:group.tracks)
            if (!track.capture.isEmpty() && decoder.pointHistories().contains(tag)) tags.append(tag);
        if (tags.isEmpty()) {
            status->setText("当前录制没有带局部变量的采集点，无法建立条件窗口。");
            return;
        }
        QDialog panel(dialog);
        panel.setObjectName("replayConditionDialog");
        panel.setWindowTitle("条件窗口 · 离线回放");
        panel.resize(900,520);
        auto *outer=new QVBoxLayout(&panel);
        auto *form=new QFormLayout;
        auto *point=new QComboBox(&panel);
        point->addItems(tags);
        auto *field=new QComboBox(&panel);
        auto *comparison=new QComboBox(&panel);
        comparison->addItem("高于",int(CaptureComparator::Above));
        comparison->addItem("低于",int(CaptureComparator::Below));
        comparison->addItem("上穿",int(CaptureComparator::CrossAbove));
        comparison->addItem("下穿",int(CaptureComparator::CrossBelow));
        comparison->addItem("等于",int(CaptureComparator::Equal));
        auto *threshold=new QDoubleSpinBox(&panel);
        threshold->setRange(-1.0e15,1.0e15);
        threshold->setDecimals(9);
        threshold->setSingleStep(1.0);
        auto *pre=new QSpinBox(&panel);
        auto *post=new QSpinBox(&panel);
        auto *cooldown=new QSpinBox(&panel);
        for (auto *spin:{pre,post,cooldown}) {
            spin->setRange(0,600000);
            spin->setSuffix(" ms");
        }
        pre->setValue(100);
        post->setValue(200);
        auto *repeat=new QCheckBox("重复捕获",&panel);
        form->addRow("采集点",point);
        form->addRow("变量",field);
        form->addRow("比较",comparison);
        form->addRow("阈值",threshold);
        form->addRow("前窗",pre);
        form->addRow("后窗",post);
        form->addRow("冷却",cooldown);
        form->addRow({},repeat);
        outer->addLayout(form);
        auto *summary=new QLabel("选择条件后点击查找。缺值不会当作零参与比较。",&panel);
        summary->setObjectName("replayConditionSummary");
        summary->setWordWrap(true);
        outer->addWidget(summary);
        auto *results=new QTableWidget(&panel);
        results->setObjectName("replayConditionResults");
        results->setColumnCount(8);
        results->setHorizontalHeaderLabels({"触发 / ns","起点 / ns","终点 / ns","样本","前窗","后窗","缺值","说明"});
        results->setSelectionBehavior(QAbstractItemView::SelectRows);
        results->setEditTriggers(QAbstractItemView::NoEditTriggers);
        results->setAlternatingRowColors(true);
        results->horizontalHeader()->setStretchLastSection(true);
        outer->addWidget(results,1);
        auto *buttons=new QHBoxLayout;
        auto *run=new QPushButton("查找",&panel);
        auto *close=new QPushButton("关闭",&panel);
        buttons->addStretch();
        buttons->addWidget(run);
        buttons->addWidget(close);
        outer->addLayout(buttons);

        auto fillFields=[&] {
            field->clear();
            const auto it=group.tracks.find(point->currentText());
            if (it==group.tracks.end()) return;
            for (int i=0;i<it->second.capture.size();++i) {
                const auto &f=it->second.capture.at(i);
                field->addItem(f.name+" · "+f.type,i);
            }
        };
        fillFields();
        connect(point,&QComboBox::currentTextChanged,&panel,[&]{fillFields();});
        connect(close,&QPushButton::clicked,&panel,&QDialog::accept);
        connect(run,&QPushButton::clicked,&panel,[&,this] {
            const auto it=group.tracks.find(point->currentText());
            bool indexOk=false;
            const int index=field->currentData().toInt(&indexOk);
            if (it==group.tracks.end() || !indexOk || index<0 || index>=it->second.capture.size()) {
                summary->setText("当前采集点没有可用于条件判断的变量。");
                return;
            }
            CaptureRule rule;
            rule.comparator=CaptureComparator(comparison->currentData().toInt());
            rule.threshold=threshold->value();
            rule.preWindowNs=quint64(pre->value())*1000000ULL;
            rule.postWindowNs=quint64(post->value())*1000000ULL;
            rule.repeat=repeat->isChecked();
            rule.cooldownNs=quint64(cooldown->value())*1000000ULL;
            rule.historyCapacity=65536;
            CaptureWindow engine;
            QString error;
            if (!engine.configure(rule) || !engine.arm()) {
                summary->setText("条件规则无效 · "+engine.lastError());
                return;
            }
            QList<CaptureSegment> segments;
            const auto historyIt=decoder.pointHistories().constFind(point->currentText());
            for (const auto &event:historyIt.value().events()) {
                double value=std::numeric_limits<double>::quiet_NaN();
                if (index<event.values.size()) {
                    bool ok=false;
                    const auto text=event.values.at(index);
                    const double parsed=text.toDouble(&ok);
                    if (ok && std::isfinite(parsed)) value=parsed;
                }
                if (const auto segment=engine.push({event.ns,value,{}})) segments.append(*segment);
            }
            if (const auto segment=engine.finish()) segments.append(*segment);
            results->setRowCount(0);
            for (const auto &segment:segments) {
                const int row=results->rowCount();
                results->insertRow(row);
                auto *trigger=new QTableWidgetItem(QString::number(segment.triggerNs));
                trigger->setData(Qt::UserRole,QString::number(segment.triggerNs));
                results->setItem(row,0,trigger);
                results->setItem(row,1,new QTableWidgetItem(QString::number(segment.firstNs)));
                results->setItem(row,2,new QTableWidgetItem(QString::number(segment.lastNs)));
                results->setItem(row,3,new QTableWidgetItem(QString::number(segment.samples.size())));
                results->setItem(row,4,new QTableWidgetItem(segment.preWindowComplete?"完整":"不足"));
                results->setItem(row,5,new QTableWidgetItem(segment.postWindowComplete?"完整":"不足"));
                results->setItem(row,6,new QTableWidgetItem(QString::number(segment.missingConditions)));
                results->setItem(row,7,new QTableWidgetItem(segment.reason));
            }
            summary->setText(QString("点位 %1 · 变量 %2 · 触发 %3 · 封存 %4 · 冲突 %5 · 冷却忽略 %6 · 缺值 %7。点击结果行可定位回放时间。")
                .arg(point->currentText(),field->currentText()).arg(engine.triggerCount())
                .arg(segments.size()).arg(engine.conflicts()).arg(engine.ignoredCooldown())
                .arg(engine.missingConditions()));
        });
        connect(results,&QTableWidget::cellClicked,&panel,[this,results](int row,int) {
            if (row<0 || row>=results->rowCount()) return;
            bool ok=false;
            const auto ns=results->item(row,0)->data(Qt::UserRole).toString().toULongLong(&ok);
            if (ok && source.seekDeviceNs(ns) && source.current()) {
                refresh(source.current()->sequence);
                status->setText(QString("已定位条件窗口触发点 · 设备时间 %1 ns · 原始记录 %2")
                    .arg(ns).arg(source.current()->sequence));
            }
        });
        panel.exec();
    }

    void openSourceAt(const QString &tag) {
        const auto site=decoder.sourceSites().value(tag);
        const QString localPath=sourceLocalPaths.value(tag,site.path);
        if (localPath.isEmpty() || !QFileInfo(localPath).isFile()) {
            status->setText("本机找不到该源码文件，仍保留设备端路径和行号："+
                (site.path.isEmpty()?QString("—"):site.path));
            return;
        }
        QFile file(localPath);
        if (!file.open(QIODevice::ReadOnly|QIODevice::Text)) {
            status->setText("无法读取源码文件："+site.path+" · "+file.errorString());
            return;
        }
        QDialog preview(dialog);
        preview.setWindowTitle(QString("源码预览 · %1 · %2:%3")
            .arg(tag,site.path).arg(site.line>0?site.line:1));
        preview.resize(980,680);
        auto *layout=new QVBoxLayout(&preview);
        auto *editor=new QPlainTextEdit(&preview);
        editor->setReadOnly(true);
        editor->setLineWrapMode(QPlainTextEdit::NoWrap);
        editor->setPlainText(QString::fromUtf8(file.readAll()));
        if (site.line>0) {
            auto cursor=editor->textCursor();
            cursor.movePosition(QTextCursor::Start);
            cursor.movePosition(QTextCursor::Down,QTextCursor::MoveAnchor,site.line-1);
            cursor.select(QTextCursor::LineUnderCursor);
            editor->setTextCursor(cursor);
            editor->ensureCursorVisible();
        }
        layout->addWidget(editor,1);
        auto *buttons=new QHBoxLayout;
        auto *open=new QPushButton("系统打开",&preview);
        auto *close=new QPushButton("关闭",&preview);
        buttons->addStretch();
        buttons->addWidget(open);
        buttons->addWidget(close);
        layout->addLayout(buttons);
        connect(open,&QPushButton::clicked,&preview,[this,site,localPath] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(localPath));
            status->setText("已请求系统打开源码文件："+localPath);
        });
        connect(close,&QPushButton::clicked,&preview,&QDialog::accept);
        preview.exec();
    }

    qint64 currentWatchEndUs() const {
        const auto *entry=source.current();
        return entry && entry->deviceNs ? qint64(entry->deviceNs/1000) : decoder.fast().lastUs();
    }

    void updateWatchVariableButton() {
        const auto &history=decoder.fast();
        if (!watchVisibilityReady) {
            watchVariables->setText("变量");
            return;
        }
        watchVariables->setText(QString("变量 %1/%2").arg(watchVisibleIds.size()).arg(history.selected().size()));
    }

    void rebuildWatchVariables() {
        if (!watchVariableMenu) return;
        watchVariableMenu->clear();
        watchVisibleIds.clear();
        watchVisibilityReady=true;
        const auto &history=decoder.fast();
        auto *all=watchVariableMenu->addAction("全部显示");
        auto *none=watchVariableMenu->addAction("全部隐藏");
        watchVariableMenu->addSeparator();
        for (const int id:history.selected()) {
            if (id<0 || id>=history.variables().size()) continue;
            watchVisibleIds.insert(id);
            auto *action=watchVariableMenu->addAction(history.variables().at(id).name);
            action->setCheckable(true);
            action->setChecked(true);
            connect(action,&QAction::toggled,this,[this,id](bool visible) {
                if (visible) watchVisibleIds.insert(id);
                else watchVisibleIds.remove(id);
                updateWatchVariableButton();
                refreshWatch(currentWatchEndUs());
            });
        }
        connect(all,&QAction::triggered,this,[this] {
            watchVisibleIds.clear();
            for (const int id:decoder.fast().selected()) watchVisibleIds.insert(id);
            for (auto *action:watchVariableMenu->actions())
                if (action->isCheckable()) action->setChecked(true);
            updateWatchVariableButton();
            refreshWatch(currentWatchEndUs());
        });
        connect(none,&QAction::triggered,this,[this] {
            watchVisibleIds.clear();
            for (auto *action:watchVariableMenu->actions())
                if (action->isCheckable()) action->setChecked(false);
            updateWatchVariableButton();
            refreshWatch(currentWatchEndUs());
        });
        updateWatchVariableButton();
    }

    void refreshWatch(qint64 endUs) {
        const auto &history=decoder.fast();
        const qint64 displayEndUs=watchFollowCurrent->isChecked() || watchLockedEndUs<0
            ? endUs : watchLockedEndUs;
        auto traces=displayEndUs ? history.traces(displayEndUs,watchWindowMs,800) : QList<WatchTrace>{};
        if (watchVisibilityReady) {
            QList<WatchTrace> visible;
            const auto &ids=history.selected();
            for (int i=0;i<traces.size() && i<ids.size();++i)
                if (watchVisibleIds.contains(ids.at(i))) visible.append(traces.at(i));
            traces=std::move(visible);
        }
        watchChart->setData(traces,watchWindowMs);
        watchChart->setViewport(displayEndUs,watchCursors[0],watchCursors[1]);
        QStringList visibleNames;
        for (const int id:history.selected())
            if ((!watchVisibilityReady || watchVisibleIds.contains(id)) && id>=0 && id<history.variables().size())
                visibleNames.append(history.variables().at(id).name);
        watchSummary->setText(QString("文件内 Watch 记录 · 样本 %1 · 速率 %2 Hz · 漏周期 %3 · 窗口 %4 ms · %5 · 变量 %6")
            .arg(history.samples()).arg(history.rate(),0,'f',2).arg(history.missed()).arg(watchWindowMs)
            .arg(watchFollowCurrent->isChecked()?QString("跟随当前记录"):QString("视窗已锁定"))
            .arg(visibleNames.isEmpty()?QString("无"):visibleNames.join("、")));
        if (watchCursors[0]<0 && watchCursors[1]<0) {
            watchCursorSummary->setText("左键设游标 A · 右键或 Shift + 左键设游标 B · 游标会吸附到最近样本");
        } else {
            QStringList lines;
            for (int cursor=0;cursor<2;++cursor) {
                if (watchCursors[cursor]<0) continue;
                qint64 snapped=-1;
                const auto values=history.readings(watchCursors[cursor],&snapped);
                QStringList readings;
                for (int i=0;i<values.size() && i<history.selected().size();++i) {
                    const int id=history.selected().at(i);
                    if (watchVisibilityReady && !watchVisibleIds.contains(id)) continue;
                    if (id>=0 && id<history.variables().size())
                        readings.append(history.variables().at(id).name+"="+values.at(i));
                }
                lines.append(QString("游标 %1 · %2 μs · %3")
                    .arg(cursor?"B":"A").arg(snapped>=0?snapped:watchCursors[cursor])
                    .arg(readings.isEmpty()?QString("无有效值"):readings.join("，")));
            }
            if (watchCursors[0]>=0 && watchCursors[1]>=0)
                lines.append(QString("A → B · Δt %1 μs").arg(watchCursors[1]-watchCursors[0]));
            watchCursorSummary->setText(lines.join("\n"));
        }
        if (watchCursors[0]>=0 && watchCursors[1]>=0) {
            const auto stats=history.rangeStats(watchCursors[0],watchCursors[1]);
            QStringList lines;
            for (int i=0;i<stats.size() && i<history.selected().size();++i) {
                const int id=history.selected().at(i);
                if (watchVisibilityReady && !watchVisibleIds.contains(id)) continue;
                const auto &stat=stats.at(i);
                lines.append(QString("%1 · n=%2 · min=%3 · max=%4 · 平均=%5 · P95=%6 · P99=%7 · 漏周期=%8")
                    .arg(stat.name).arg(stat.samples).arg(stat.minimum).arg(stat.maximum)
                    .arg(stat.average).arg(stat.p95).arg(stat.p99).arg(stat.gaps));
            }
            watchRangeSummary->setText(QString("区间统计 A→B · Δt %1 μs · P95/P99 采用最近秩 · 平均值可能有数值舍入\n%2")
                .arg(watchCursors[1]-watchCursors[0])
                .arg(lines.isEmpty()?QString("没有可见变量"):lines.join("\n")));
        } else {
            watchRangeSummary->setText("区间统计将在设置 A、B 两个游标后显示");
        }
    }

    void setPlaying(bool enabled) {
        if (enabled && (source.size()<=0 || source.position()+1>=source.size()))
            enabled=false;
        playing=enabled;
        if (!playing) {
            if (playTimer) playTimer->stop();
            playPause->setText("播放");
            playPause->setEnabled(source.size()>0 && source.position()+1<source.size());
            return;
        }
        playPause->setText("暂停");
        if (playTimer) playTimer->start(1);
    }

    void playStep() {
        if (!playing) return;
        const auto *before=source.current();
        const quint64 beforeNs=before?before->deviceNs:0;
        RecordingEntry entry;
        if (!source.next(entry)) {
            setPlaying(false);
            return;
        }
        refresh(entry.sequence);
        if (source.position()+1>=source.size()) {
            setPlaying(false);
            return;
        }
        if (!playing) return;
        const quint64 deltaNs=entry.deviceNs>beforeNs && beforeNs ? entry.deviceNs-beforeNs : 1000000ULL;
        const double speed=std::max(0.01,playSpeed->currentData().toDouble());
        const int delay=std::clamp(qRound(double(deltaNs)/1000000.0/speed),1,2000);
        playTimer->start(delay);
    }

    explicit Impl(ReplayDialog *d,QString p):QObject(d),dialog(d),path(std::move(p)) {
        dialog->setWindowTitle("EmbWave · 离线录制");
        dialog->resize(980,620);
        auto *outer=new QVBoxLayout(dialog);
        metadata->setTextFormat(Qt::PlainText);
        metadata->setWordWrap(true);
        outer->addWidget(metadata);
        table->setColumnCount(5);
        table->setHorizontalHeaderLabels({"序号","类型","设备时间 / ns","载荷 / bytes","状态"});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        auto *splitter=new QSplitter(Qt::Vertical);
        splitter->addWidget(table);
        details->setReadOnly(true);
        details->setPlaceholderText("选择一个记录块查看解码详情");
        analysisTabs->addTab(details,"详情");
        auto *watchPage=new QWidget;
        auto *watchLayout=new QVBoxLayout(watchPage);
        watchSummary->setWordWrap(true);
        watchSummary->setObjectName("replayWatchSummary");
        watchChart->setObjectName("replayWatchChart");
        watchLayout->addWidget(watchSummary);
        watchCursorSummary->setObjectName("replayWatchCursorSummary");
        watchCursorSummary->setWordWrap(true);
        watchLayout->addWidget(watchCursorSummary);
        watchRangeSummary->setObjectName("replayWatchRangeSummary");
        watchRangeSummary->setWordWrap(true);
        watchLayout->addWidget(watchRangeSummary);
        watchVariables->setObjectName("replayWatchVariables");
        watchVariables->setText("变量");
        watchVariables->setPopupMode(QToolButton::InstantPopup);
        watchVariableMenu=new QMenu(watchVariables);
        watchVariables->setMenu(watchVariableMenu);
        auto *watchControls=new QHBoxLayout;
        watchControls->addWidget(watchVariables);
        watchFollowCurrent->setObjectName("replayWatchFollow");
        watchFollowCurrent->setChecked(true);
        watchFollowCurrent->setToolTip("开启时随当前原始记录移动，关闭后保留当前 Watch 视窗");
        watchControls->addWidget(watchFollowCurrent);
        watchControls->addStretch();
        watchLayout->addLayout(watchControls);
        watchChart->setMinimumHeight(220);
        watchLayout->addWidget(watchChart,1);
        analysisTabs->addTab(watchPage,"Watch 波形");
        auto *pointPage=new QWidget;
        auto *pointLayout=new QVBoxLayout(pointPage);
        pointSummary->setWordWrap(true);
        pointTable->setObjectName("replayPointTable");
        pointLayout->addWidget(pointSummary);
        pointTable->setColumnCount(7);
        pointTable->setHorizontalHeaderLabels({"采集点","序号","设备时间 / ns","间隔 / ns","CPU","变量值","源码位置"});
        pointTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        pointTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        pointTable->setAlternatingRowColors(true);
        pointLayout->addWidget(pointTable,1);
        analysisTabs->addTab(pointPage,"采集点事件");
        auto *sourcePage=new QWidget;
        auto *sourceLayout=new QVBoxLayout(sourcePage);
        sourceSummary->setWordWrap(true);
        auto *sourceControls=new QHBoxLayout;
        sourceBuildRoot->setObjectName("replaySourceBuildRoot");
        sourceBuildRoot->setPlaceholderText("设备编译根，例如 /home/nvidia/RadarApp");
        sourceBuildRoot->setToolTip("用于把 DWARF 绝对路径转换为相对路径。留空时按源码文件所在目录匹配文件名。");
        sourceLocalRoot->setObjectName("replaySourceLocalRoot");
        sourceLocalRoot->setPlaceholderText("本机源码根目录");
        sourceLocalRoot->setToolTip("选择包含源码 checkout 的本机目录，自动匹配会校验 DWARF 文件摘要（若录制提供）。");
        sourceControls->addWidget(new QLabel("编译根"));
        sourceControls->addWidget(sourceBuildRoot,1);
        sourceControls->addWidget(new QLabel("本机根"));
        sourceControls->addWidget(sourceLocalRoot,1);
        sourceAutoMatch->setObjectName("replaySourceAutoMatch");
        sourceControls->addWidget(sourceAutoMatch);
        sourceLayout->addLayout(sourceControls);
        sourceVersion->setObjectName("replaySourceVersion");
        sourceVersion->setWordWrap(true);
        sourceLayout->addWidget(sourceVersion);
        sourceLayout->addWidget(sourceSummary);
        sourceTable->setObjectName("replaySourceTable");
        sourceTable->setColumnCount(5);
        sourceTable->setHorizontalHeaderLabels({"采集点","源码文件","行号","指令","本机状态"});
        sourceTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        sourceTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        sourceTable->setAlternatingRowColors(true);
        sourceTable->horizontalHeader()->setStretchLastSection(true);
        sourceTable->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Stretch);
        sourceTable->horizontalHeader()->setSectionResizeMode(3,QHeaderView::Stretch);
        sourceLayout->addWidget(sourceTable,1);
        analysisTabs->addTab(sourcePage,"源码位置");
        auto *framePage=new QWidget;
        auto *frameLayout=new QVBoxLayout(framePage);
        frameSummary->setWordWrap(true);
        frameLayout->addWidget(frameSummary);
        frameTimeline->setObjectName("replayFrameTimeline");
        frameTimeline->setMinimumHeight(220);
        frameLayout->addWidget(frameTimeline,1);
        analysisTabs->addTab(framePage,"连续时间线");
        splitter->addWidget(analysisTabs);
        splitter->setStretchFactor(0,4);
        splitter->setStretchFactor(1,1);
        outer->addWidget(splitter,1);
        auto *bar=new QHBoxLayout;
        bar->addWidget(previous);
        bar->addWidget(next);
        playPause->setObjectName("replayPlayPause");
        playPause->setToolTip("按录制中相邻设备时间推进，点击暂停");
        bar->addWidget(playPause);
        playSpeed->setObjectName("replayPlaySpeed");
        playSpeed->addItem("0.25×",0.25);
        playSpeed->addItem("0.5×",0.5);
        playSpeed->addItem("1×",1.0);
        playSpeed->addItem("2×",2.0);
        playSpeed->addItem("4×",4.0);
        playSpeed->setCurrentIndex(2);
        playSpeed->setToolTip("离线播放速度，按相邻设备时间缩放");
        bar->addWidget(playSpeed);
        compare->setObjectName("replayFrameCompare");
        compare->setToolTip("比较已重建帧的阶段时间和变量值");
        compare->setEnabled(false);
        bar->addWidget(compare);
        batchAnalysis->setObjectName("replayBatchAnalysis");
        batchAnalysis->setToolTip("对当前录制重建的多帧执行分位数统计、阶段耗时统计和异常筛选");
        batchAnalysis->setEnabled(false);
        bar->addWidget(batchAnalysis);
        conditionCapture->setObjectName("replayConditionCapture");
        conditionCapture->setToolTip("在已解码的局部变量事件上查找前后窗条件段");
        conditionCapture->setEnabled(false);
        bar->addWidget(conditionCapture);
        bar->addWidget(new QLabel("定位设备时间"));
        time->setPlaceholderText("例如 1000000000");
        bar->addWidget(time,1);
        auto *seek=new QPushButton("定位");
        bar->addWidget(seek);
        outer->addLayout(bar);
        latest->setObjectName("replayLatest");
        latest->setToolTip("跳到录制文件的最后一个记录块，并把 Watch 视窗跟随到最新设备时间");
        bar->insertWidget(3,latest);
        playTimer=new QTimer(this);
        playTimer->setSingleShot(true);
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        outer->addWidget(status);
        connect(previous,&QPushButton::clicked,this,[this]{
            RecordingEntry entry;
            if (source.previous(entry)) refresh(entry.sequence);
        });
        connect(next,&QPushButton::clicked,this,[this]{
            RecordingEntry entry;
            if (source.next(entry)) refresh(entry.sequence);
        });
        connect(playPause,&QPushButton::clicked,this,[this] { setPlaying(!playing); });
        connect(playTimer,&QTimer::timeout,this,[this] { playStep(); });
        connect(playSpeed,qOverload<int>(&QComboBox::currentIndexChanged),this,[this] {
            if (playing && playTimer) playTimer->start(1);
        });
        connect(latest,&QPushButton::clicked,this,[this] {
            if (source.size()<=0) return;
            watchLockedEndUs=-1;
            watchFollowCurrent->setChecked(true);
            source.seekIndex(source.size()-1);
            const auto *entry=source.current();
            if (entry) refresh(entry->sequence);
        });
        connect(watchFollowCurrent,&QCheckBox::toggled,this,[this](bool follow) {
            if (follow) watchLockedEndUs=-1;
            else watchLockedEndUs=currentWatchEndUs();
            refreshWatch(currentWatchEndUs());
        });
        connect(seek,&QPushButton::clicked,this,[this]{
            bool ok=false;
            const auto ns=time->text().trimmed().toULongLong(&ok);
            if (ok && source.seekDeviceNs(ns) && source.current()) refresh(source.current()->sequence);
            else status->setText("没有找到不小于该设备时间的有效记录。");
        });
        connect(table,&QTableWidget::itemSelectionChanged,this,[this] {
            const auto rows=table->selectionModel()->selectedRows();
            if (rows.isEmpty()) return;
            const auto sequence=table->item(rows.first().row(),0)->text().toULongLong();
            refresh(sequence);
        });
        watchChart->selectTime=[this](qint64 us,int second) {
            if (us<0) return;
            qint64 snapped=-1;
            decoder.fast().readings(us,&snapped);
            watchCursors[second?1:0]=snapped>=0?snapped:us;
            const auto ns=quint64(watchCursors[second?1:0])*1000;
            if (source.seekDeviceNs(ns) && source.current()) refresh(source.current()->sequence);
        };
        watchChart->zoom=[this](int delta) {
            static const QList<int> spans{100,250,500,1000,2000,5000,10000,30000,60000};
            int index=spans.indexOf(watchWindowMs);
            if (index<0) index=6;
            watchWindowMs=spans.at(std::clamp(index+delta,0,int(spans.size())-1));
            const auto *entry=source.current();
            const qint64 endUs=entry && entry->deviceNs ? qint64(entry->deviceNs/1000) : decoder.fast().lastUs();
            refreshWatch(endUs);
        };
        frameTimeline->framePicked=[this](quint64 id,int lane) {
            const auto *row=decoder.frames().find(id);
            if (!row) return;
            quint64 ns=row->firstNs;
            if (lane>=0 && lane<row->hits.size() && row->hits.at(lane).size()==1)
                ns=row->hits.at(lane).front().ns;
            if (source.seekDeviceNs(ns) && source.current()) refresh(source.current()->sequence);
        };
        connect(sourceTable,&QTableWidget::cellDoubleClicked,this,[this](int row,int) {
            if (row<0 || row>=sourceTable->rowCount()) return;
            openSourceAt(sourceTable->item(row,0)->text());
        });
        connect(pointTable,&QTableWidget::cellDoubleClicked,this,[this](int row,int) {
            if (row<0 || row>=pointTable->rowCount()) return;
            openSourceAt(pointTable->item(row,0)->text());
        });
        connect(pointTable,&QTableWidget::cellClicked,this,[this](int row,int) {
            if (row<0 || row>=pointTable->rowCount()) return;
            bool ok=false;
            const auto ns=pointTable->item(row,2)->text().toULongLong(&ok);
            const auto tag=pointTable->item(row,0)->text();
            if (ok && source.seekDeviceNs(ns) && source.current()) {
                refresh(source.current()->sequence);
                status->setText(QString("已定位采集点 %1 · 设备时间 %2 ns · 当前原始记录 %3")
                    .arg(tag).arg(ns).arg(source.current()->sequence));
            }
        });
        connect(compare,&QPushButton::clicked,this,[this] {
            const auto rows=decoder.frames().window();
            if (!compareGroup || rows.size()<2) return;
            FrameCompareDialog dialogCompare(dialog,*compareGroup,rows,decoder.frameTags());
            dialogCompare.locate=[this](quint64 id,int zero) {
                const auto *row=decoder.frames().find(id);
                if (!row) return;
                quint64 ns=row->firstNs;
                if (zero>=0 && zero<row->hits.size() && row->hits.at(zero).size()==1)
                    ns=row->hits.at(zero).front().ns;
                if (source.seekDeviceNs(ns) && source.current()) refresh(source.current()->sequence);
            };
            dialogCompare.comparisonChanged=[this](quint64 baseId,quint64 otherId,int) {
                frameTimeline->setComparison(baseId,otherId);
            };
            dialogCompare.syncComparison();
            dialogCompare.exec();
            frameTimeline->setComparison(0,0);
        });
        connect(batchAnalysis,&QPushButton::clicked,this,[this] {
            const auto rows=decoder.frames().window();
            if (rows.isEmpty() || decoder.frameTags().isEmpty()) return;
            BatchAnalysisDialog panel(rows,decoder.frameTags(),dialog);
            panel.framePicked=[this](quint64 id) {
                const auto *row=decoder.frames().find(id);
                if (!row) return;
                if (source.seekDeviceNs(row->firstNs) && source.current()) {
                    refresh(source.current()->sequence);
                    status->setText(QString("已定位批量分析帧 %1 · 设备时间 %2 ns").arg(id).arg(row->firstNs));
                }
            };
            panel.exec();
        });
        connect(conditionCapture,&QPushButton::clicked,this,[this] { openConditionalCapture(); });
        connect(sourceAutoMatch,&QPushButton::clicked,this,[this] {
            const auto localRoot=QDir::cleanPath(sourceLocalRoot->text().trimmed());
            if (localRoot.isEmpty() || !QFileInfo(localRoot).isDir()) {
                sourceVersion->setText("自动匹配失败 · 本机源码根目录不存在或不可读");
                return;
            }
            QString buildRoot=sourceBuildRoot->text().trimmed();
            if (buildRoot.isEmpty()) {
                const auto first=decoder.sourceSites().isEmpty()?QString():decoder.sourceSites().constBegin().value().path;
                buildRoot=first.isEmpty()?QString("."):QFileInfo(first).path();
            }
            const auto version=source::readSourceVersion(localRoot);
            sourceVersion->setText(version.valid()
                ? QString("源码版本 · %1 · %2%3")
                    .arg(version.commit.left(12),version.branch.isEmpty()?QString("分支未知"):version.branch,
                         version.dirty?QString(" · 工作区有修改"):QString())
                : QString("源码版本 · 未关联 Git · %1").arg(version.error));
            int matched=0,verified=0,ambiguous=0,missing=0;
            for (int row=0;row<sourceTable->rowCount();++row) {
                const auto tag=sourceTable->item(row,0)->text();
                const auto site=decoder.sourceSites().value(tag);
                const auto result=source::matchFile(site.path,{},buildRoot,localRoot);
                if (result.matched()) {
                    sourceLocalPaths.insert(tag,result.localPath);
                    ++matched;
                }
                if (result.status==source::MatchStatus::matched) ++verified;
                if (result.status==source::MatchStatus::ambiguous) ++ambiguous;
                if (result.status==source::MatchStatus::notFound) ++missing;
                sourceTable->item(row,1)->setText(result.matched()?result.localPath:site.path);
                sourceTable->item(row,4)->setText(source::matchStatusText(result.status));
            }
            sourceSummary->setText(QString("自动匹配完成 · %1 个源码位置 · 成功 %2 · 摘要验证 %3 · 候选冲突 %4 · 未找到 %5。双击成功行查看本机源码。")
                .arg(sourceTable->rowCount()).arg(matched).arg(verified).arg(ambiguous).arg(missing));
        });
        QString error;
        if (!source.open(path,error)) {
            metadata->setText("无法打开录制文件");
            status->setText(error);
            previous->setEnabled(false);
            next->setEnabled(false);
            playPause->setEnabled(false);
            playSpeed->setEnabled(false);
            seek->setEnabled(false);
            return;
        }
        const auto &m=source.metadata();
        const auto decoded=decoder.decode(source,m["arch"].toString());
        rebuildWatchVariables();
        compareGroup=std::make_unique<PointGroup>(decoder.pointGroup());
        bool hasConditionPoints=false;
        for (const auto &[tag,track]:compareGroup->tracks)
            if (!track.capture.isEmpty() && decoder.pointHistories().contains(tag)) {
                hasConditionPoints=true;
                break;
            }
        conditionCapture->setEnabled(hasConditionPoints);
        sourceTable->setRowCount(0);
        QStringList sourceTags=decoder.sourceSites().keys();
        std::sort(sourceTags.begin(),sourceTags.end());
        for (int i=0;i<sourceTags.size();++i) {
            const auto &tag=sourceTags.at(i);
            const auto site=decoder.sourceSites().value(tag);
            sourceTable->insertRow(i);
            sourceTable->setItem(i,0,new QTableWidgetItem(tag));
            auto *pathItem=new QTableWidgetItem(site.path);
            pathItem->setData(Qt::UserRole,site.path);
            sourceTable->setItem(i,1,pathItem);
            sourceTable->setItem(i,2,new QTableWidgetItem(site.line?QString::number(site.line):"—"));
            sourceTable->setItem(i,3,new QTableWidgetItem(site.instruction));
            sourceTable->setItem(i,4,new QTableWidgetItem(QFileInfo(site.path).isFile()?"本机可用":"仅记录路径"));
        }
        sourceSummary->setText(sourceTags.isEmpty()?"录制中没有封存源码位置元数据。":
            QString("已封存 %1 个采集点源码位置。双击本机文件可在只读预览中定位到封存行号，也可从预览请求系统打开。")
                .arg(sourceTags.size()));
        metadata->setText(QString("文件   %1\n会话   %2\n架构   %3\n记录块   %4 · 有设备时间 %5")
            .arg(path,m["sessionId"].toString("—"),m["arch"].toString("—"))
            .arg(source.size()).arg(source.timedEntryCount()));
        for (int i=0;i<source.entries().size() && i<20000;++i) {
            const auto &entry=source.entries().at(i);
            table->insertRow(i);
            table->setItem(i,0,new QTableWidgetItem(QString::number(entry.sequence)));
            table->setItem(i,1,new QTableWidgetItem(ReplaySource::kindName(entry.kind)));
            table->setItem(i,2,new QTableWidgetItem(entry.deviceNs?QString::number(entry.deviceNs):"—"));
            table->setItem(i,3,new QTableWidgetItem(QString::number(entry.payload.size())));
            table->setItem(i,4,new QTableWidgetItem(decoder.statusAt(i)));
        }
        const auto decodeSummary=QString("快照 %1 · EWF1 %2 · 点 JSON %3 · 条件段 %4 · 配置 %5 · Gap %6 · 无效 %7")
            .arg(decoded.snapshots).arg(decoded.fastBlocks).arg(decoded.pointFrames)
            .arg(decoded.conditionSegments).arg(decoded.configs).arg(decoded.gaps).arg(decoded.invalid);
        if (source.size()>20000) status->setText("仅显示前 20,000 个记录块。"+decodeSummary);
        else status->setText(source.statusText()+"\n"+decodeSummary);
        compare->setEnabled(decoder.frames().window().size()>=2 && decoder.frameTags().size()>=2);
        batchAnalysis->setEnabled(!decoder.frames().window().isEmpty() && decoder.frameTags().size()>=2);
        refreshOfflinePanels(source.size()>0 ? source.entries().first().deviceNs : 0,false);
        previous->setEnabled(false);
        next->setEnabled(source.size()>0);
        playPause->setEnabled(source.size()>1);
        playSpeed->setEnabled(source.size()>1);
        latest->setEnabled(source.size()>0);
        if (source.size()>0) {
            RecordingEntry entry;
            source.next(entry);
            refresh(entry.sequence);
        }
    }

    void refresh(quint64 sequence) {
        int row=-1;
        for (int i=0;i<table->rowCount();++i)
            if (table->item(i,0)->text()==QString::number(sequence)) {row=i;break;}
        if (row>=0) {
            source.seekIndex(row);
            table->selectRow(row);
            table->scrollToItem(table->item(row,0),QAbstractItemView::PositionAtCenter);
        }
        previous->setEnabled(source.position()>0);
        next->setEnabled(source.position()+1<source.size());
        playPause->setEnabled(source.size()>0 && (playing || source.position()+1<source.size()));
        latest->setEnabled(source.size()>0 && source.position()+1<source.size());
        const auto *entry=source.current();
        if (!entry) return;
        status->setText(QString("当前序号 %1 · %2 · %3")
            .arg(entry->sequence).arg(ReplaySource::kindName(entry->kind)).arg(source.statusText()));
        const int index=source.position();
        const auto &state=decoder.stateAt(index);
        QString text=QString("当前块\n序号   %1\n类型   %2\n设备时间   %3 ns\n载荷   %4 bytes\n校验   %5\n\n截至当前块的解码状态")
            .arg(entry->sequence).arg(ReplaySource::kindName(entry->kind))
            .arg(entry->deviceNs).arg(entry->payload.size()).arg(decoder.statusAt(index));
        text+=QString("\n系统快照 %1 · EWF1 %2 · 点帧 %3 · 点事件 %4 · 条件段 %5 · 配置 %6 · Gap %7 · 无效 %8")
            .arg(state.snapshots).arg(state.fastBlocks).arg(state.pointFrames)
            .arg(state.pointEvents).arg(state.conditionSegments).arg(state.configs)
            .arg(state.gaps).arg(state.invalid);
        if (entry->kind==RecordingKind::Snapshot && state.hasSystem) {
            text+="\n\n截至当前块的系统状态\n"
                +QString("架构   %1\n进程   %2 · 线程 %3\nCPU   %4 %\n内存   %5 GiB\n采集器   %6")
                    .arg(state.arch).arg(state.processCount).arg(state.threadCount)
                    .arg(state.cpu,0,'f',1).arg(state.memoryGB,0,'f',3).arg(state.collectorVersion);
        } else if (entry->kind==RecordingKind::FastEwf) {
            text+="\n\n截至当前块的 Watch 状态\n"
                +QString("样本 %1 · 速率 %2 Hz · 漏周期 %3\n变量 %4")
                    .arg(state.fastSamples).arg(state.fastRate,0,'f',2).arg(state.fastMissed)
                    .arg(state.fastVariables.isEmpty()?QString("—"):state.fastVariables.join("、"));
        } else if (entry->kind==RecordingKind::Gap || entry->kind==RecordingKind::Config ||
                   entry->kind==RecordingKind::ConditionJson) {
            text+="\n\n原始载荷\n"+QString::fromUtf8(entry->payload).left(4096);
        }
        /* Keep the current block's summary separate from the final file summary. */
        text+="\n\n文件最终解码汇总\n"
            +QString("系统快照 %1 · EWF1 %2 · 点帧 %3 · 点事件 %4 · 条件段 %5 · 配置 %6 · Gap %7 · 无效 %8")
                .arg(decoder.stats().snapshots).arg(decoder.stats().fastBlocks).arg(decoder.stats().pointFrames)
                .arg(decoder.stats().pointEvents).arg(decoder.stats().conditionSegments)
                .arg(decoder.stats().configs).arg(decoder.stats().gaps).arg(decoder.stats().invalid);
        details->setPlainText(text);
        refreshOfflinePanels(entry->deviceNs,entry->deviceNs!=0);
    }

    void refreshOfflinePanels(quint64 currentNs,bool useCurrentTime) {
        const auto &history=decoder.fast();
        const qint64 endUs=currentNs ? qint64(currentNs/1000) : (useCurrentTime?history.lastUs():0);
        refreshWatch(endUs);

        pointTable->setRowCount(0);
        QStringList tags=decoder.pointHistories().keys();
        std::sort(tags.begin(),tags.end());
        int rows=0;
        constexpr int maxRows=20000;
        for (const auto &tag:tags) {
            const auto historyIt=decoder.pointHistories().constFind(tag);
            if (historyIt==decoder.pointHistories().cend()) continue;
            const auto &events=historyIt.value().events();
            for (const auto &event:events) {
                if (!useCurrentTime) continue;
                if (currentNs && event.ns>currentNs) continue;
                if (rows>=maxRows) break;
                pointTable->insertRow(rows);
                pointTable->setItem(rows,0,new QTableWidgetItem(tag));
                pointTable->setItem(rows,1,new QTableWidgetItem(QString::number(event.ordinal)));
                pointTable->setItem(rows,2,new QTableWidgetItem(QString::number(event.ns)));
                pointTable->setItem(rows,3,new QTableWidgetItem(QString::number(event.delta)));
                pointTable->setItem(rows,4,new QTableWidgetItem(QString::number(event.cpu)));
                QStringList values;
                for (const auto &value:event.values)
                    values.append(value.isNull()?QString("<缺测>"):value);
                pointTable->setItem(rows,5,new QTableWidgetItem(values.isEmpty()?QString("—"):values.join(" | ")));
                pointTable->setItem(rows,6,new QTableWidgetItem(decoder.pointSites().value(tag,"—")));
                ++rows;
            }
            if (rows>=maxRows) break;
        }
        int total=0;
        for (const auto &tag:tags) {
            const auto historyIt=decoder.pointHistories().constFind(tag);
            if (historyIt!=decoder.pointHistories().cend()) total+=int(historyIt.value().events().size());
        }
        pointSummary->setText(QString("文件内采集点事件 · 当前可见 %1 · 总事件 %2 · 保留上限 %3 · 缺测字段保持为空，不填零")
            .arg(rows).arg(total).arg(maxRows));

        QList<FrameRow> frameRows;
        if (useCurrentTime && currentNs) frameRows=decoder.frames().window(0,currentNs);
        else if (useCurrentTime) frameRows=decoder.frames().window();
        quint64 selectedId=0;
        if (useCurrentTime && currentNs) {
            for (const auto &row:frameRows)
                if (row.firstNs<=currentNs) selectedId=row.id;
        }
        frameTimeline->setFrames(decoder.frameTags(),frameRows,selectedId,0);
        frameSummary->setText(QString("%1 · 当前窗口 %2 帧 · 总重建 %3 帧 · 业务键关联只使用已记录的 frame-config，不按时间邻近猜测")
            .arg(decoder.frameStatus()).arg(frameRows.size()).arg(decoder.frames().window().size()));
    }
};

ReplayDialog::ReplayDialog(QString path,QWidget *parent):QDialog(parent),impl_(std::make_unique<Impl>(this,std::move(path))) {}
ReplayDialog::~ReplayDialog()=default;

} // namespace monitor

\r\n