#include "window.h"
#include "build_info.h"
#include "help.h"
#include "connect_dialog.h"
#include "health_panel.h"
#include "debug_page.h"
#include "conditional_recorder.h"
#include "recording.h"
#include "replay_dialog.h"
#include "widgets.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QUuid>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QStyle>
#include <QTextDocument>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QJsonObject>
#include <atomic>
#include <algorithm>
#include <array>

namespace monitor {
namespace {
QIcon waveIcon() {
    QPixmap image(64,64);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#1582f8"));
    p.drawRoundedRect(1,1,62,62,13,13);
    p.setPen(QPen(Qt::white,4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    p.drawPolyline(QPolygonF{{9,33},{19,33},{25,14},{35,51},{42,25},{47,33},{55,33}});
    return QIcon(image);
}

QIcon deviceIndicator(bool online) {
    QPixmap image(24,24);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(2);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(online ? QColor("#28c990") : QColor("#8996a6"));
    p.drawEllipse(2,2,8,8);
    return QIcon(image);
}

void setColors(bool dark) {
    QPalette p;
    auto pair=[dark](const char *night,const char *day){return QColor(dark?night:day);};
    const auto canvas=pair("#0d141c","#f2f5f9");
    const auto panel=pair("#131e29","#ffffff");
    const auto button=pair("#1a2a39","#f8fafc");
    const auto text=pair("#e7eef8","#152436");
    const auto muted=pair("#a8bbcf","#52677c");
    const auto line=pair("#324458","#c5d1df");
    const auto link=pair("#63b6ff","#0062c8");
    const auto selected=pair("#193b60","#d7eaff");
    p.setColor(QPalette::Window,canvas);
    p.setColor(QPalette::Base,panel);
    p.setColor(QPalette::AlternateBase,button);
    p.setColor(QPalette::Button,button);
    p.setColor(QPalette::Text,text);
    p.setColor(QPalette::WindowText,text);
    p.setColor(QPalette::ButtonText,text);
    p.setColor(QPalette::PlaceholderText,muted);
    p.setColor(QPalette::ToolTipBase,panel);
    p.setColor(QPalette::ToolTipText,text);
    p.setColor(QPalette::Highlight,selected);
    p.setColor(QPalette::HighlightedText,text);
    p.setColor(QPalette::Link,link);
    p.setColor(QPalette::Mid,line);
    for(auto role:{QPalette::Text,QPalette::WindowText,QPalette::ButtonText})
        p.setColor(QPalette::Disabled,role,muted);
    qApp->setPalette(p);
    auto style = QStringLiteral(R"qss(
        QWidget { font: 13px "Microsoft YaHei UI","Noto Sans CJK SC","Segoe UI",sans-serif; }
        QFrame#panel, QFrame#side { background: palette(base); border: 1px solid %1; border-radius: 4px; }
        QFrame#side { border-width: 0 1px 0 0; border-radius:0; }
        QFrame#status { border-top:1px solid %1; }
        QFrame#toolbar { border-bottom:1px solid %1; }
        QLabel { background: transparent; }
        QLabel#section { font-size: 15px; font-weight: 600; }
        QLabel#heading, QLabel#processName { font-size: 18px; font-weight:600; }
        QLabel#muted, QLabel#processEvents { color:%2; }
        QLabel#live { color:%4; }
        QLabel#demo { color:%5; font-weight:600; }
        QPushButton, QLineEdit, QComboBox { border:1px solid %1; padding:4px 9px; border-radius:4px; min-height:18px; }
        QLineEdit, QComboBox { background:palette(base); }
        QPushButton { background:palette(button); }
        QPushButton:hover, QPushButton:checked { background:palette(highlight); border-color:%3; }
        QPushButton#primary, QPushButton#connectDevice, QPushButton#addDevice, QPushButton#processAdd, QPushButton#editDashboard, QPushButton#processWatch { border-color:%3; color:%3; }
        QSpinBox { border:1px solid %1; padding:4px; border-radius:4px; min-height:18px; }
        QPushButton#link { color:%3; padding:2px; border:0; background:transparent; }
        QPushButton[nav="true"] { border:0; background:transparent; padding:8px 14px; border-bottom:3px solid transparent; border-radius:0; font-size:14px; }
        QPushButton[nav="true"]:checked { border-bottom:3px solid #2996ff; font-weight:600; }
        QPushButton[side="true"] { border:1px solid transparent; background:transparent; text-align:left; padding:7px 8px; }
        QPushButton[side="true"]:checked { background:palette(highlight); border:1px solid %3; }
        QPushButton[nav="true"]:hover, QPushButton[side="true"]:hover { background:palette(highlight); }
        QTableView { background:palette(base); border:1px solid %1; border-radius:3px; outline:0; }
        QTableView::item { border-bottom:1px solid %1; }
        QTableView::item:selected { background:palette(highlight); color:palette(text); }
        QHeaderView::section { border:0; background:palette(button); border-bottom:1px solid %1; height:26px; padding:0 4px; font-weight:600; }
        QMenuBar, QMenu { background:palette(base); }
        QMenuBar::item { padding:4px 10px; }
        QMenuBar::item:selected, QMenu::item:selected { background:palette(highlight); }
        QProgressBar { background:palette(window); border:1px solid %1; border-radius:3px; }
        QProgressBar::chunk { background:#238bf3; border-radius:2px; }
        QScrollBar:vertical { width:10px; background:palette(window); }
        QScrollBar::handle:vertical { background:%1; min-height:24px; border-radius:3px; }
        QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical { height:0; }
    )qss").arg(line.name(),muted.name(),link.name(),
                pair("#42d796","#137c51").name(),pair("#efb966","#975307").name());
    qApp->setStyleSheet(style);
}
QLabel *label(QString text,const char *role) {
    auto *w=new QLabel(text);
    w->setObjectName(role);
    return w;
}
QPushButton *choice(QString text,QString name,const char *type) {
    auto *b=new QPushButton(text);
    b->setCheckable(true);
    b->setObjectName(name);
    b->setProperty(type,true);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

bool sameConditionalRule(const ConditionalPointRule &a,const ConditionalPointRule &b) {
    const auto &x=a.capture;
    const auto &y=b.capture;
    return a.tag==b.tag && a.fieldIndex==b.fieldIndex &&
        x.comparator==y.comparator && x.threshold==y.threshold &&
        x.preWindowNs==y.preWindowNs && x.postWindowNs==y.postWindowNs &&
        x.repeat==y.repeat && x.cooldownNs==y.cooldownNs &&
        x.historyCapacity==y.historyCapacity &&
        x.segmentCapacity==y.segmentCapacity;
}
} // namespace

struct Window::Impl : QObject {
    Window *window;
    DemoSource source;
    Snapshot displayed;
    QList<Session*> sessions;
    RecordingController recording;
    ConditionalPointRecorder conditionalRecorder;
    std::optional<ConditionalPointRule> deviceConditionPending;
    std::optional<ConditionalPointRule> deviceConditionActive;
    std::optional<ConditionalPointRule> deviceConditionClosing;
    Session *deviceConditionSession=nullptr;
    std::atomic<Session*> recordingSession{nullptr};
    QHash<int, QString> demoInterfaces;
    bool live=false;
    const bool testing=qApp->property("testMode").toBool();
    QTimer timer, repaintTimer;
    int current=0;
    bool dark=true;
    QSettings settings{QSettings::IniFormat,QSettings::UserScope,"EmbWave","desktop"};
    OverviewPage *overview=nullptr;
    ProcessPage *process=nullptr;
    DashboardPage *dashboard=nullptr;
    DebugPage *debug=nullptr;
    QStackedWidget *pages=new QStackedWidget;
    QButtonGroup *tabs=new QButtonGroup(this);
    QList<QPushButton*> devices;
    QScrollArea *listArea=new QScrollArea;
    QVBoxLayout *deviceList=new QVBoxLayout;
    QFrame *side=new QFrame;
    QScrollArea *workspaceArea=new QScrollArea;
    QVBoxLayout *workspaceList=new QVBoxLayout;
    QList<QPushButton *> workspaces;
    QPushButton *theme=new QPushButton, *pause=new QPushButton("暂停显示"), *toggle=new QPushButton;
    QPushButton *mode=new QPushButton, *remove=new QPushButton("移除"), *edit=new QPushButton("连接设置");
    QLabel *badge=label({},"demo"), *details=label({},"muted");
    QLabel *status=label({},"muted");
    QLabel *indicator=label({},"live");
    QComboBox *period=new QComboBox;
    QPushButton *logButton=new QPushButton("连接记录  ›");
    QDialog *logDialog=nullptr;
    HealthPanel *health=nullptr;
    QPlainTextEdit *log=nullptr;
    QAction *disconnectAll=nullptr;
    QAction *recordStart=nullptr, *recordStop=nullptr;

    explicit Impl(Window *w):QObject(w),window(w) {
        w->setWindowIcon(waveIcon());
        w->setMinimumSize(1050,680);
        w->resize(QSize(1400,860).boundedTo(w->screen()->availableSize() - QSize(40,60)));
        auto *central=new QWidget;
        w->setCentralWidget(central);
        auto *outer=new QVBoxLayout(central);
        outer->setContentsMargins(0,0,0,0);
        outer->setSpacing(0);
        auto *split=new QHBoxLayout;
        split->setSpacing(0);
        outer->addLayout(split,1);
        side->setObjectName("side");
        side->setFixedWidth(206);
        split->addWidget(side);
        auto *tree=new QVBoxLayout(side);
        tree->setContentsMargins(10,12,10,10);
        tree->setSpacing(5);
        auto *brand=new QHBoxLayout;
        auto *logo=new QLabel;
        logo->setPixmap(w->windowIcon().pixmap(24,24));
        brand->addWidget(logo);
        brand->addWidget(label("EmbWave","heading"),1);
        tree->addLayout(brand);
        tree->addSpacing(12);
        auto *deviceHeader=new QHBoxLayout;
        deviceHeader->addWidget(label("设备","section"),1);
        auto *add=new QPushButton("＋ SSH");
        add->setObjectName("addDevice");
        add->setToolTip("添加 Linux 设备");
        deviceHeader->addWidget(add);
        tree->addLayout(deviceHeader);
        listArea->setFrameShape(QFrame::NoFrame);
        listArea->setMinimumHeight(114);
        listArea->setWidgetResizable(true);
        listArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *listWidget=new QWidget;
        listWidget->setLayout(deviceList);
        deviceList->setContentsMargins(0,0,0,0);
        deviceList->setAlignment(Qt::AlignTop);
        listArea->setWidget(listWidget);
        listWidget->setAutoFillBackground(false);
        listArea->viewport()->setAutoFillBackground(false);
        tree->addWidget(listArea,1);
        tree->addSpacing(12);
        tree->addWidget(label("工作区","section"));
        workspaceArea->setWidgetResizable(true);
        workspaceArea->setFrameShape(QFrame::NoFrame);
        workspaceArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        workspaceList->setContentsMargins(0,0,0,0);
        workspaceList->setSpacing(2);
        workspaceList->setAlignment(Qt::AlignTop);
        auto *workspaceWidget=new QWidget;
        workspaceWidget->setLayout(workspaceList);
        workspaceArea->setWidget(workspaceWidget);
        workspaceWidget->setAutoFillBackground(false);
        workspaceArea->viewport()->setAutoFillBackground(false);
        tree->addWidget(workspaceArea);
        tree->addStretch(0);
        tree->addSpacing(10);
        details->setWordWrap(true);
        details->setTextFormat(Qt::PlainText);
        details->setObjectName("connectionDetails");
        details->setMaximumHeight(82);
        details->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        tree->addWidget(details);
        logButton->setObjectName("connectionLog");
        tree->addWidget(logButton);
        connect(logButton,&QPushButton::clicked,this,[this]{showLog();});
        auto *manage=new QHBoxLayout;
        manage->addWidget(edit,1);
        manage->addWidget(remove);
        tree->addLayout(manage);
        tree->addWidget(toggle);
        tree->addWidget(mode);
        mode->setToolTip("实机与演示分别保存工作区。已连接的设备仍在后台采集。");
        mode->setObjectName("switchSource");
        edit->setObjectName("editDevice");
        remove->setObjectName("removeDevice");
        connect(add,&QPushButton::clicked,this,[this]{login(-1);});
        connect(edit,&QPushButton::clicked,this,[this]{login(current);});
        connect(remove,&QPushButton::clicked,this,[this]{removeDevice();});
        connect(mode,&QPushButton::clicked,this,[this]{if (dashboard->requestLeave()) switchMode(!live);});
        auto *main=new QVBoxLayout;
        main->setSpacing(0);
        split->addLayout(main,1);
        auto *toolbar=new QFrame;
        toolbar->setObjectName("toolbar");
        main->addWidget(toolbar);
        auto *bar=new QHBoxLayout(toolbar);
        bar->setContentsMargins(6,1,10,1);
        const QStringList names{"设备总览","进程","仪表盘","调试工作区"};
        for(int i=0;i<names.size();++i) {
            auto *b=choice(names[i],QString("nav%1").arg(i),"nav");
            tabs->addButton(b,i);
            bar->addWidget(b);
        }
        connect(tabs,&QButtonGroup::idClicked,this,[this](int i){navigate(i);});
        bar->addStretch();
        bar->addWidget(badge);
        bar->addSpacing(6);
        bar->addWidget(indicator);
        period->setObjectName("samplePeriod");
        for (int ms : samplePeriods) period->addItem(intervalText(ms),ms);
        period->setMinimumWidth(92);
        connect(period,&QComboBox::activated,this,[this](int row) {
            if (!live || row<0) return;
            sessions[current]->setInterval(period->itemData(row).toInt());
            saveProfiles();
            render();
        });
        bar->addWidget(period);
        bar->addSpacing(4);
        pause->setObjectName("pause");
        pause->setCheckable(true);
        bar->addWidget(pause);
        theme->setObjectName("themeSwitch");
        bar->addWidget(theme);
        auto *content=new QVBoxLayout;
        content->setContentsMargins(10,9,10,9);
        main->addLayout(content,1);
        pages->setObjectName("pages");
        content->addWidget(pages);
        auto *foot=new QFrame;
        foot->setObjectName("status");
        auto *bottom=new QHBoxLayout(foot);
        bottom->setContentsMargins(12,4,12,4);
        status->setTextFormat(Qt::PlainText);
        status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bottom->addWidget(status,1);
        bottom->addWidget(label(releaseName,"muted"));
        outer->addWidget(foot);

        auto *file=w->menuBar()->addMenu("文件");
        file->addAction("添加 SSH 设备",add,&QPushButton::click)->setShortcut(QKeySequence("Ctrl+N"));
        file->addAction("退出",w,&QWidget::close);
        auto *capture=w->menuBar()->addMenu("录制");
        recordStart=capture->addAction("开始录制",this,[this]{startRecording();});
        recordStop=capture->addAction("停止录制",this,[this]{stopRecording(true);});
        capture->addAction("打开录制…",this,[this]{openRecording();});
        capture->addSeparator();
        capture->addAction("录制目录",this,[this]{
            const auto path=recording.path();
            QMessageBox::information(window,"录制状态",path.isEmpty()?QStringLiteral("当前没有活动录制"):
                                     QStringLiteral("当前录制文件\n%1").arg(path));
        });
        auto *deviceMenu=w->menuBar()->addMenu("设备");
        deviceMenu->addAction("上一台设备",this,[this]{cycleDevice(-1);})->setShortcut(QKeySequence("Ctrl+PgUp"));
        deviceMenu->addAction("下一台设备",this,[this]{cycleDevice(1);})->setShortcut(QKeySequence("Ctrl+PgDown"));
        deviceMenu->addSeparator();
        deviceMenu->addAction("连接 / 断开当前设备",toggle,&QPushButton::click);
        disconnectAll=deviceMenu->addAction("断开全部 SSH 连接",this,[this]{
            for(auto *s:sessions) if(s->active()) s->stop();
        });
        auto *view=w->menuBar()->addMenu("视图");
        for(int i=0;i<names.size();++i) {
            auto *a=view->addAction(names[i],this,[this,i]{navigate(i);});
            a->setShortcut(QKeySequence(QString("Ctrl+%1").arg(i+1)));
        }
        view->addSeparator();
        view->addAction("切换深浅主题",theme,&QPushButton::click);
        view->addAction("暂停 / 继续显示",pause,&QPushButton::click);
        addHelpMenu(w, QFileInfo(settings.fileName()).absolutePath());
        connect(theme,&QPushButton::clicked,this,[this]{applyTheme(!dark);});
        connect(pause,&QPushButton::toggled,this,[this](bool frozen){
            pause->setText(frozen?"继续显示":"暂停显示");
            if(!frozen) sync();
            render();
        });
        connect(toggle,&QPushButton::clicked,this,[this]{
            if(live) {
                auto *s=sessions.at(current);
                if(s->active()) s->stop(); else login(current);
                return;
            }
            source.setOnline(current,!source.snapshot().devices.at(current).online);
            sync();
            render();
        });
        repaintTimer.setSingleShot(true);
        repaintTimer.setInterval(33);
        connect(&repaintTimer,&QTimer::timeout,this,[this]{
            if (live && !pause->isChecked()) { sync(); render(); }
        });
        applyTheme(testing || settings.value("dark",true).toBool());
        updateRecordingActions();
        if(!testing) loadProfiles();
        switchMode(!sessions.isEmpty());
        connect(&timer,&QTimer::timeout,this,[this]{
            if(live) return;
            source.advance();
            if(!pause->isChecked()) {sync(); render();}
        });
        timer.start(1000);
    }

    ~Impl() override {
        stopRecording(false);
        // Let managed collectors shut down concurrently before QObject destroys
        // each session and joins its worker.
        for (auto *session:sessions) {
            session->rawFrame={};
            session->changed={};
            if (session->active()) session->stop();
        }
    }

    void updateTracking() {
        for(int i=0;i<displayed.devices.size();++i) {
            auto keys=process->tracked(i);
            keys.unite(dashboard->tracked(i));
            if(live) sessions.at(i)->setTracked(keys);
            else source.setTracked(i,keys);
        }
    }

    QString activeKey() const {return live?"dashboard/live":"dashboard/demo";}
    void updateWorkspaces() {
        const auto names=dashboard->workspaceNames();
        process->setWorkspaces(names);
        while (workspaces.size()>names.size()) {
            auto *b=workspaces.takeLast();
            workspaceList->removeWidget(b);
            b->hide();
            b->deleteLater();
        }
        const int selected=dashboard->currentWorkspace();
        for (int i=0;i<names.size();++i) {
            if (i>=workspaces.size()) {
                auto *b=choice({},QString("workspace%1").arg(i),"side");
                workspaces.append(b);
                workspaceList->addWidget(b);
                connect(b,&QPushButton::clicked,this,[this,i]{
                    if (dashboard->activate(i)) navigate(2);
                    else render();
                });
            }
            auto *b=workspaces.at(i);
            b->setText("▦   "+b->fontMetrics().elidedText(names.at(i),Qt::ElideRight,134).replace("&","&&"));
            b->setToolTip(Qt::convertFromPlainText(names.at(i)));
            b->setChecked(pages->currentIndex()==2 && i==selected);
        }
        workspaceArea->setFixedHeight(std::clamp(int(names.size()),1,4)*38);
        if (selected<workspaces.size()) workspaceArea->ensureWidgetVisible(workspaces.at(selected),0,1);
    }

    void updateRecordingActions() {
        if (!recordStart || !recordStop) return;
        recordStart->setEnabled(live && !recording.active());
        recordStop->setEnabled(recording.active());
        recordStart->setText(recording.active()?"录制中":"开始录制");
    }

    void record(RecordingKind kind,const QByteArray &payload,quint64 deviceNs) {
        if (!recording.active()) return;
        if (recording.push(kind,payload,deviceNs)) return;
        const auto failure=recording.failure();
        if (failure.isEmpty()) return;
        QMetaObject::invokeMethod(this,[this,failure] {
            if (!recording.active()) return;
            stopRecording(false);
            status->setText("录制已停止 · "+failure);
            updateRecordingActions();
        },Qt::QueuedConnection);
    }

    bool startConditional(Session *session,const ConditionalPointRule &rule,QString &error) {
        if (!session || recordingSession.load(std::memory_order_acquire)!=session) {
            error="条件采集点不属于当前录制设备";
            return false;
        }
        if (!recording.active()) {
            error="请先开始全量录制";
            return false;
        }
        return conditionalRecorder.start(recording,rule,error);
    }

    bool startDeviceConditional(Session *session,const ConditionalPointRule &rule,
                                QString &error) {
        if (!session || recordingSession.load(std::memory_order_acquire)!=session) {
            error="设备条件采集点不属于当前录制设备";
            return false;
        }
        if (!recording.active()) {
            error="请先开始全量录制";
            return false;
        }
        if (deviceConditionPending || deviceConditionActive || deviceConditionClosing) {
            error="已有设备条件采集正在运行";
            return false;
        }
        deviceConditionPending=rule;
        deviceConditionSession=session;
        return true;
    }

    bool armDeviceConditional(Session *session,const ConditionalPointRule &rule,
                              QString &error) {
        if (!session || deviceConditionSession!=session || !deviceConditionPending ||
            !sameConditionalRule(*deviceConditionPending,rule)) {
            error="设备条件布防回执与请求不一致";
            return false;
        }
        deviceConditionActive=rule;
        deviceConditionPending.reset();
        return true;
    }

    bool stopDeviceConditional(Session *session,const QString &reason,QString &error) {
        if (!deviceConditionPending && !deviceConditionActive) {
            if (deviceConditionClosing && reason=="设备条件已停止")
                deviceConditionClosing.reset();
            if (!deviceConditionClosing) deviceConditionSession=nullptr;
            return true;
        }
        if (session && deviceConditionSession!=session) {
            if (reason=="用户停止") {
                error="设备条件采集来源已切换";
                return false;
            }
        }
        if (reason=="录制停止" && deviceConditionActive)
            deviceConditionClosing=deviceConditionActive;
        else deviceConditionClosing.reset();
        deviceConditionPending.reset();
        deviceConditionActive.reset();
        if (!deviceConditionClosing) deviceConditionSession=nullptr;
        return true;
    }

    bool ingestConditional(Session *session,const QByteArray &payload,QString &error) {
        if (!session || recordingSession.load(std::memory_order_acquire)!=session) {
            error="条件事件来源不是当前录制设备";
            return false;
        }
        if (!conditionalRecorder.active()) {
            error="条件录制尚未启动";
            return false;
        }
        return conditionalRecorder.ingest(payload,error);
    }

    bool stopConditional(Session *session,const QString &reason,QString &error) {
        if (!conditionalRecorder.active()) return true;
        if (session && recordingSession.load(std::memory_order_acquire)!=session) {
            if (reason=="用户停止") {
                error="条件录制来源已切换";
                return false;
            }
            return conditionalRecorder.interrupt("条件录制来源已切换",error);
        }
        if (reason=="用户停止") return conditionalRecorder.stop(error);
        return conditionalRecorder.interrupt(reason,error);
    }

    bool ingestConditionalSegment(Session *session,const QByteArray &payload,
                                  quint64 deviceNs,QString &error) {
        if (!session || recordingSession.load(std::memory_order_acquire)!=session) {
            error="条件段来源不是当前录制设备";
            return false;
        }
        if (!recording.active()) {
            error="全量录制尚未启动";
            return false;
        }
        const auto *expected=deviceConditionActive?&*deviceConditionActive:
            deviceConditionClosing?&*deviceConditionClosing:nullptr;
        if (!expected || deviceConditionSession!=session) {
            error="设备条件采集尚未完成布防";
            return false;
        }
        ConditionalPointRule rule;
        CaptureSegment segment;
        if (!decodeConditionalSegment(payload,rule,segment,error)) return false;
        if (!sameConditionalRule(rule,*expected)) {
            error="设备条件段规则与当前布防不一致";
            return false;
        }
        const auto timestamp=segment.triggerNs?segment.triggerNs:deviceNs;
        if (!recording.push(RecordingKind::ConditionJson,payload,timestamp)) {
            error=recording.failure().isEmpty()?QString("条件段写盘失败"):recording.failure();
            return false;
        }
        return true;
    }

    bool ingestRecoveredConditionalSegment(Session *session,const QByteArray &payload,
                                           quint64 deviceNs,QString &error) {
        if (!session || recordingSession.load(std::memory_order_acquire)!=session) {
            error="历史条件段来源不是当前录制设备";
            return false;
        }
        if (!recording.active()) {
            error="请先开始全量录制，再取回历史条件段";
            return false;
        }
        ConditionalPointRule rule;
        CaptureSegment segment;
        if (!decodeConditionalSegment(payload,rule,segment,error)) return false;
        const auto timestamp=segment.triggerNs?segment.triggerNs:deviceNs;
        if (!recording.push(RecordingKind::ConditionJson,payload,timestamp)) {
            error=recording.failure().isEmpty()?QString("历史条件段写盘失败"):recording.failure();
            return false;
        }
        return true;
    }

    void startRecording() {
        if (!live || current<0 || current>=sessions.size()) {
            QMessageBox::information(window,"开始录制","请先连接并选择一台 Linux 设备。");
            return;
        }
        const auto defaultName=QDir::current().filePath(
            "embwave-"+QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss")+".ewr");
        const auto path=QFileDialog::getSaveFileName(window,"开始 EmbWave 录制",defaultName,
                                                      "EmbWave recording (*.ewr)");
        if (path.isEmpty()) return;
        auto *session=sessions.at(current);
        const auto &device=session->device();
        QJsonObject metadata{{"format","EWREC1"},{"application","EmbWave"},
            {"version",releaseName},{"scope","current-device"},
            {"sessionId",device.sessionId},{"arch",device.arch},
            {"collectorVersion",device.collectorVersion},
            {"deviceAlias",session->profile().alias}};
        QString error;
        if (!recording.start(path,metadata,error)) {
            QMessageBox::warning(window,"无法开始录制",error);
            return;
        }
        recordingSession.store(session,std::memory_order_release);
        debug->emitRecordingConfig();
        status->setText("录制中 · "+QFileInfo(path).fileName());
        updateRecordingActions();
    }

    void stopRecording(bool notify) {
        if (!recording.active()) {
            updateRecordingActions();
            return;
        }
        QString conditionalError;
        if (debug) debug->stopConditional("录制停止");
        const bool conditionalOk=!conditionalRecorder.active() ||
            conditionalRecorder.stop(conditionalError);
        QString error;
        const auto path=recording.path();
        const auto dropped=recording.dropped();
        const bool recordingOk=recording.stop(error);
        recordingSession.store(nullptr,std::memory_order_release);
        deviceConditionPending.reset();
        deviceConditionActive.reset();
        deviceConditionClosing.reset();
        deviceConditionSession=nullptr;
        const bool ok=recordingOk && conditionalOk;
        if (error.isEmpty() && !conditionalOk) error=conditionalError;
        updateRecordingActions();
        if (!notify) return;
        QString message=ok?QString("录制已封存\n%1").arg(path):
                         QString("录制未完整封存\n%1").arg(error);
        if (dropped) message+=QString("\n丢弃块 %1，已尽量写入 Gap 记录").arg(dropped);
        QMessageBox::information(window,ok?"录制完成":"录制异常",message);
    }

    void openRecording() {
        const auto path=QFileDialog::getOpenFileName(window,"打开 EmbWave 录制",{},
                                                      "EmbWave recording (*.ewr);;所有文件 (*.*)");
        if (path.isEmpty()) return;
        ReplayDialog dialog(path,window);
        dialog.exec();
    }

    void resetPages(bool keepDashboard, bool keepProcess) {
        if (debug) pages->removeWidget(debug);
        if (keepDashboard) pages->removeWidget(dashboard);
        if (keepProcess) pages->removeWidget(process);
        while(pages->count()) delete pages->widget(0);
        pages->addWidget(overview=new OverviewPage);
        if (!keepProcess) process=new ProcessPage;
        pages->addWidget(process);
        if (!keepDashboard) dashboard=new DashboardPage;
        pages->addWidget(dashboard);
        if (!debug) debug=new DebugPage;
        pages->addWidget(debug);
        debug->rawFastBlock=[this](Session *session,const QByteArray &payload,quint64 deviceNs) {
            if (recordingSession.load(std::memory_order_acquire)!=session) return;
            record(RecordingKind::FastEwf,payload,deviceNs);
        };
        debug->rawPointEvent=[this](Session *session,const QByteArray &payload,quint64 deviceNs) {
            if (recordingSession.load(std::memory_order_acquire)!=session) return;
            record(RecordingKind::PointJson,payload,deviceNs);
        };
        debug->conditionalStart=[this](Session *session,const ConditionalPointRule &rule,QString &error) {
            return startConditional(session,rule,error);
        };
        debug->conditionalDeviceStart=[this](Session *session,const ConditionalPointRule &rule,
                                             QString &error) {
            return startDeviceConditional(session,rule,error);
        };
        debug->conditionalDeviceArmed=[this](Session *session,const ConditionalPointRule &rule,
                                             QString &error) {
            return armDeviceConditional(session,rule,error);
        };
        debug->conditionalIngest=[this](Session *session,const QByteArray &payload,QString &error) {
            return ingestConditional(session,payload,error);
        };
        debug->conditionalStop=[this](Session *session,const QString &reason,QString &error) {
            return stopConditional(session,reason,error);
        };
        debug->conditionalDeviceStop=[this](Session *session,const QString &reason,QString &error) {
            return stopDeviceConditional(session,reason,error);
        };
        debug->conditionalSegment=[this](Session *session,const QByteArray &payload,
                                         quint64 deviceNs,QString &error) {
            return ingestConditionalSegment(session,payload,deviceNs,error);
        };
        debug->conditionalRecoveredSegment=[this](Session *session,const QByteArray &payload,
                                                  quint64 deviceNs,QString &error) {
            return ingestRecoveredConditionalSegment(session,payload,deviceNs,error);
        };
        debug->rawConfig=[this](Session *session,const QByteArray &payload) {
            if (recordingSession.load(std::memory_order_acquire)!=session) return;
            record(RecordingKind::Config,payload,0);
        };
        if (!keepDashboard) {
            const auto dir=QFileInfo(settings.fileName()).absoluteDir();
            const auto file=testing ? QString() : dir.filePath(live?"dashboards.json":"dashboards-demo.json");
            dashboard->initialize(displayed,file);
            if (!testing && settings.contains(activeKey())) dashboard->activate(settings.value(activeKey()).toInt());
        } else dashboard->refresh(displayed);
        dashboard->workspacesChanged=[this]{
            if (!testing) settings.setValue(activeKey(),dashboard->currentWorkspace());
            updateWorkspaces();
        };
        dashboard->editingChanged=[this](bool editing){side->setVisible(!editing);};
        updateWorkspaces();
        overview->changeDevice=[this](int i){chooseDevice(i);};
        overview->changeInterface=[this](int i,const QString &name){
            if(live) {
                sessions.at(i)->setInterface(name);
                saveProfiles();
            } else {
                demoInterfaces[i]=name;
            }
            // When paused, selecting a NIC must project the frozen frame.
            selectInterface(displayed.devices[i],name);
            if (live && displayed.devices.at(i).ip.isEmpty()) displayed.devices[i].ip=sessions.at(i)->profile().host;
            render();
        };
        overview->showProcess=[this](int pid){navigate(1); if(pid) process->selectProcess(pid);};
        process->trackingChanged=dashboard->trackingChanged=[this]{updateTracking();};
        if (live) process->watchProcess=[this](int i,const Process &p) {
            if (live && i>=0 && i<sessions.size()) sessions.at(i)->openWatch(window,p);
        };
        if (live) process->debugProcess=[this](int i,const Process &p) {
            if (!live || i<0 || i>=sessions.size()) return;
            navigate(3);
            debug->open(sessions.at(i),p);
        };
        process->addToDashboard=[this](int i,const Process &p){
            process->addMetric(i,p,dashboard->currentWorkspace(),0);
        };
        process->addMetric=[this](int i,const Process &p,int target,int metric){
            if (!dashboard->activate(target)) return;
            navigate(2);
            dashboard->addProcess(i,p,metric);
        };
        updateTracking();
    }

    void sync() {
        if(!live) {
            displayed=source.snapshot();
            for(auto it=demoInterfaces.cbegin();it!=demoInterfaces.cend();++it)
                selectInterface(displayed.devices[it.key()],it.value());
            return;
        }
        displayed.devices.clear();
        displayed.seconds=0;
        const auto now=QDateTime::currentDateTime();
        QHash<QString,int> labels;
        for(auto *s:sessions) ++labels[s->device().name];
        for(auto *s:sessions) {
            auto &d=displayed.devices.emplaceBack(s->device());
            d.dashboardId=s->property("profileId").toString();
            if(labels.value(d.name)>1) d.name+=" · "+s->profile().address();
            // A disconnection appends one empty slot after the last reading.
            const int gap=d.online ? 0 : d.intervalMs;
            if (d.lastSample.isValid())
                d.displayAge=std::clamp((d.lastSample.msecsTo(now)-gap)/1000.,0.,605.);
        }
    }

    void switchMode(bool real, int index=0) {
        if (recording.active()) stopRecording(false);
        const bool keepDashboard=live && real && !sessions.isEmpty();
        const bool appended=keepDashboard && sessions.size()>displayed.devices.size();
        if (live && !real) for (auto *session:sessions) session->setTracked({});
        if(logDialog) logDialog->hide();
        live=real && !sessions.isEmpty();
        if (!live && debug) debug->closeSession();
        current=live ? index : 0;
        const QSignalBlocker block(pause);
        pause->setChecked(false);
        pause->setText("暂停显示");
        sync();
        qDeleteAll(devices);
        devices.clear();
        for(int i=0;i<displayed.devices.size();++i) {
            auto *b=choice({},QString("device%1").arg(i),"side");
            b->setIconSize(QSize(12,12));
            deviceList->addWidget(b);
            devices.append(b);
            connect(b,&QPushButton::clicked,this,[this,i]{chooseDevice(i);});
        }
        toggle->setObjectName(live?"disconnectLive":"disconnectDemo");
        mode->setText(live?"进入离线演示":"返回实机设备");
        mode->setVisible(!sessions.isEmpty());
        edit->setVisible(live);
        remove->setVisible(live);
        logButton->setVisible(live);
        badge->setText(live?"SSH   实机":"模拟数据");
        badge->setObjectName(live?"live":"demo");
        badge->style()->unpolish(badge);
        badge->style()->polish(badge);
        window->setWindowTitle(live?"EmbWave    ·    Linux 设备监控    /    SSH":"EmbWave    ·    Linux 设备监控    /    离线演示");
        resetPages(keepDashboard,appended);
        navigate(0);
        revealDevice();
    }

    void loadProfiles() {
        QSet<QString> identities;
        const auto size=settings.beginReadArray("devices");
        for(int i=0;i<size;++i) {
            settings.setArrayIndex(i);
            Profile p;
            p.host=settings.value("host").toString();
            p.port=settings.value("port",22).toUInt();
            p.user=settings.value("user").toString();
            p.alias=settings.value("alias").toString();
            p.privateKey=settings.value("key").toString();
            p.remoteDir=settings.value("dir").toString();
            p.interfaceName=settings.value("interface").toString();
            const int ms=settings.value("intervalMs",1000).toInt();
            if (validInterval(ms)) p.intervalMs=ms;
            p.reconnect=settings.value("reconnect",true).toBool();
            if (p.host.isEmpty() || !p.port || p.user.isEmpty()) continue;
            auto id=settings.value("id").toString();
            if (QUuid(id).isNull() || identities.contains(id)) {
                id=QUuid::createUuid().toString(QUuid::WithoutBraces);
                settings.setValue("id",id);
            }
            identities.insert(id);
            sessions.append(makeSession(p,id));
        }
        settings.endArray();
    }

    void saveProfiles() {
        if(testing) return;
        settings.remove("devices");
        settings.beginWriteArray("devices",sessions.size());
        for(int i=0;i<sessions.size();++i) {
            settings.setArrayIndex(i);
            const auto &p=sessions[i]->profile();
            settings.setValue("id",sessions[i]->property("profileId"));
            settings.setValue("host",p.host);
            settings.setValue("port",p.port);
            settings.setValue("user",p.user);
            settings.setValue("alias",p.alias);
            settings.setValue("key",p.privateKey);
            settings.setValue("dir",p.remoteDir);
            settings.setValue("interface",p.interfaceName);
            settings.setValue("intervalMs",p.intervalMs);
            settings.setValue("reconnect",p.reconnect);
        }
        settings.endArray();
        settings.sync();
    }

    QString hostKey(const Profile &p) const {
        return "trustedHosts/"+QString::fromLatin1(p.endpoint().toUtf8().toHex());
    }

    Session *makeSession(const Profile &p,QString id={}) {
        auto *session=new Session(p,this);
        session->setProperty("profileId",id.isEmpty()?QUuid::createUuid().toString(QUuid::WithoutBraces):id);
        session->rawFrame=[this,session](const QByteArray &payload,quint64 deviceNs) {
            if (recordingSession.load(std::memory_order_acquire)!=session) return;
            record(RecordingKind::Snapshot,payload,deviceNs);
        };
        session->changed=[this,session]{
            if (logDialog && logDialog->isVisible() && live && session==sessions.at(current)) updateLog();
            if (!live) {
                updateDisconnectAction();
                mode->setText(QString("返回实机设备 · %1 台在线").arg(std::count_if(
                    sessions.cbegin(),sessions.cend(),[](auto *entry){return entry->device().online;})));
                return;
            }
            // Nearby live samples share a render pass. Connection state changes
            // still reach the sidebar immediately, even while data is frozen.
            if (session->device().online && session->state().startsWith("在线")
                && devices.at(sessions.indexOf(session))->property("online").toBool()) {
                if (!pause->isChecked() && !repaintTimer.isActive()) repaintTimer.start();
                return;
            }
            if (!pause->isChecked()) sync();
            render();
        };
        session->verify=[this,p](const QString &fp) {
            if(!trustHost(window,p,fp)) return false;
            if(!testing) {
                settings.setValue(hostKey(p),fp);
                settings.sync();
            }
            return true;
        };
        return session;
    }

    void login(int index) {
        if(index>=0 && sessions.at(index)->active()) return;
        if (!dashboard->requestLeave()) return;
        auto input=askLogin(window,index<0 ? Profile{} : sessions.at(index)->profile(),index>=0);
        if(!input) return;
        const auto &p=input->profile;
        for(int i=0;i<sessions.size();++i) {
            const auto &existing=sessions.at(i)->profile();
            if(i!=index && existing.endpoint()==p.endpoint()) {
                QMessageBox::information(window,"已添加设备","此主机和端口已存在，请选择设备后使用连接设置。");
                return;
            }
        }
        if(index<0) {
            sessions.append(makeSession(p));
            index=sessions.size()-1;
        } else if (sessions[index]->profile()==p) {
            sessions[index]->start(std::move(input->secret),testing?QString():settings.value(hostKey(p)).toString());
            return;
        } else {
            const auto &old=sessions[index]->profile();
            const auto id=p.endpoint()==old.endpoint() && p.user==old.user ?
                sessions.at(index)->property("profileId").toString() : QString();
            delete sessions[index];
            sessions[index]=makeSession(p,id);
        }
        saveProfiles();
        switchMode(true,index);
        sessions[index]->start(std::move(input->secret),testing?QString():settings.value(hostKey(p)).toString());
    }

    void removeDevice() {
        auto *s=sessions.at(current);
        if(s->active()) return;
        if (!dashboard->requestLeave()) return;
        const auto affected=dashboard->references(s->property("profileId").toString());
        QString warning="移除所选设备的本地配置及已记录的指纹？";
        if (!affected.isEmpty()) warning+="\n以下工作区的关联数据源将变为待匹配\n"+affected.join("、");
        if(QMessageBox::question(window,"移除设备",Qt::convertFromPlainText(warning),
                                 QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        if(!testing) settings.remove(hostKey(s->profile()));
        delete sessions.takeAt(current);
        saveProfiles();
        switchMode(!sessions.isEmpty(),std::min(current,int(sessions.size())-1));
    }

    void updateDisconnectAction() {
        disconnectAll->setEnabled(std::any_of(sessions.cbegin(),sessions.cend(),[](auto *s){return s->active();}));
    }

    void showLog() {
        if(!live) return;
        if(!logDialog) {
            logDialog=new QDialog(window);
            logDialog->resize(750,570);
            auto *layout=new QVBoxLayout(logDialog);
            health=new HealthPanel;
            layout->addWidget(health);
            log=new QPlainTextEdit;
            log->setReadOnly(true);
            layout->addWidget(log);
            layout->addWidget(label("本次会话最近 64 次状态变化  ·  本机时间  ·  仅保存在内存中","muted"));
        }
        updateLog();
        logDialog->show();
        logDialog->raise();
        logDialog->activateWindow();
    }

    void updateLog() {
        const auto *s=sessions.at(current);
        logDialog->setWindowTitle("连接记录 · "+s->profile().label());
        health->refresh(s->device());
        const auto text=s->diagnostics().join('\n');
        if(log->toPlainText()!=text) log->setPlainText(text);
        log->setPlaceholderText("尚未连接");
    }

    void applyTheme(bool value) {
        dark=value;
        setColors(dark);
        theme->setText(dark?"浅色主题":"深色主题");
        if(!qApp->property("testMode").toBool()) settings.setValue("dark",dark);
    }
    void navigate(int i) {
        if (i!=2 && pages->currentIndex()==2 && !dashboard->requestLeave()) {
            tabs->button(2)->setChecked(true);
            return;
        }
        tabs->button(i)->setChecked(true);
        pages->setCurrentIndex(i);
        render();
    }
    void chooseDevice(int i) {
        if(i<0 || i>=devices.size()) return;
        if (pages->currentIndex()==2 && !dashboard->requestLeave()) {render();return;}
        if (recording.active() && i!=current) stopRecording(false);
        current=i;
        navigate(pages->currentIndex()==2 ? 0 : pages->currentIndex());
        if (logDialog && logDialog->isVisible()) updateLog();
        revealDevice();
    }
    void cycleDevice(int delta) {
        const int n=int(devices.size());
        if (n>0) chooseDevice((current+delta+n)%n);
    }
    void revealDevice() {
        QTimer::singleShot(0,this,[this] {
            if(current>=0 && current<devices.size()) listArea->ensureWidgetVisible(devices.at(current),0,2);
        });
    }
    void render() {
        const int page=pages->currentIndex();
        updateDisconnectAction();
        dashboard->refresh(displayed);
        int online=0;
        for(int i=0;i<displayed.devices.size();++i) {
            const auto &d=displayed.devices.at(i);
            auto *b=devices[i];
            const bool connected=live?sessions[i]->device().online:d.online;
            if (b->icon().isNull() || b->property("online").toBool()!=connected) {
                b->setIcon(deviceIndicator(connected));
                b->setProperty("online",connected);
            }
            auto shortText=[b](QString s){return b->fontMetrics().elidedText(s,Qt::ElideRight,134).replace("&","&&");};
            auto line=connected ? d.ip : QStringLiteral("已离线");
            if (live) {
                const auto *session=sessions.at(i);
                const auto &p=session->profile();
                line=connected ? "在线 · "+(p.alias.isEmpty()?intervalText(session->device().intervalMs):p.address())
                               : session->state();
                b->setToolTip(Qt::convertFromPlainText(p.label()+"\n"+p.address()+"  ·  "+session->state()));
            } else b->setToolTip(d.ip);
            b->setText(shortText(d.name)+"\n"+shortText(line));
            b->setChecked(i==current && page!=2);
            online+=int(connected);
        }
        for(int i=0;i<workspaces.size();++i) workspaces[i]->setChecked(page==2 && i==dashboard->currentWorkspace());
        const auto &dev=displayed.devices.at(current);
        auto *s=live?sessions.at(current):nullptr;
        const auto state=live?s->state():QStringLiteral("离线演示");
        const bool active=live && s->active();
        toggle->setText(live?(active?(s->device().online?"断开连接":"取消连接"):"连接设备"):
                        (dev.online?"断开 ":"重连 ")+dev.name);
        toggle->setEnabled(live?state!="正在断开":!pause->isChecked());
        edit->setEnabled(!active);
        remove->setEnabled(!active);
        details->setText(live?(s->profile().address()+"\n"+state):QStringLiteral("演示控制"));
        details->setToolTip(Qt::convertFromPlainText(details->text()));
        period->setVisible(live && page!=2 && page!=3);
        pause->setVisible(page!=3);
        indicator->setVisible(page!=3);
        if(live) {
            period->setCurrentIndex(period->findData(s->profile().intervalMs));
            period->setEnabled(s->canSetInterval() && !pause->isChecked());
            period->setToolTip(Qt::convertFromPlainText("采样周期 · "+s->profile().label()+
                "\n在线修改将只重启本设备的采集会话，并重建该设备的曲线。"));
        }
        const auto cadence=page==2 ? dashboard->cadence() : QString();
        indicator->setText(pause->isChecked() ? "已暂停" : !live ? "●  1 s" :
                           page==2 ? (online ? cadence : QStringLiteral("未连接")) :
                           dev.online ? "●  采样" : "目标周期");
        auto message=pause->isChecked()?QStringLiteral("画面暂停，后台持续采样"):
                     live ? QStringLiteral("目标周期 ")+intervalText(s->profile().intervalMs)
                          : QStringLiteral("采样周期 1 s");
        if(live && !pause->isChecked() && dev.online)
            message=QString("目标 %1    |    采样均值 %2    |    采集器 PID %3    |    耗时 %4 ms    |    帧 %5")
                .arg(intervalText(dev.intervalMs), dev.timing.device.count
                    ? QString::number(dev.timing.device.meanMs,'f',1)+" ms" : QStringLiteral("—"))
                .arg(dev.collectorPid).arg(dev.sampleMs,0,'f',1).arg(dev.sequence);
        if(live && page==2 && !pause->isChecked()) message=online ? cadence+"    |    接收时间近似对齐" : "暂无实时数据";
        if(page==3) message=live ? "工作区独立采样    |    以工作区内的进程和采样状态为准" : "请连接 SSH 实机后选择调试目标";
        status->setText(QString("%1    |    %2 / %3 台在线    |    %4").arg(live && page==2?"仪表盘":state).arg(online)
                        .arg(displayed.devices.size()).arg(message));
        status->setToolTip(status->text());
        window->setProperty("liveOnline",live && s->device().online);
        window->setProperty("collectorPid",dev.collectorPid);
        window->setProperty("liveSession",dev.sessionId);
        window->setProperty("liveSeq",qulonglong(dev.sequence));
        window->setProperty("intervalMs",dev.intervalMs);
        window->setProperty("connectionState",state);
        if(page==0) overview->refresh(displayed,current);
        else if(page==1) process->refresh(displayed,current);
        else if(page==3) debug->refresh(s);
    }
};

Window::Window() : ui_(new Impl(this)) {}
void Window::closeEvent(QCloseEvent *event) {
    if (ui_->dashboard && !ui_->dashboard->requestLeave()) event->ignore();
    else QMainWindow::closeEvent(event);
}
} // namespace monitor
