#include "window.h"
#include "connect_dialog.h"
#include "widgets.h"
#include <QApplication>
#include <QButtonGroup>
#include <QFrame>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QStyle>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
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
        QPushButton#primary, QPushButton#connectDevice, QPushButton#addDevice, QPushButton#processAdd, QPushButton#editDashboard { border-color:%3; color:%3; }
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
} // namespace

struct Window::Impl : QObject {
    Window *window;
    DemoSource source;
    Snapshot displayed;
    QList<Session*> sessions;
    bool live=false;
    const bool testing=qApp->property("testMode").toBool();
    QTimer timer;
    int current=0, workspace=0;
    bool dark=true;
    QSettings settings{QSettings::IniFormat,QSettings::UserScope,"EmbWave","desktop"};
    OverviewPage *overview=nullptr;
    ProcessPage *process=nullptr;
    DashboardPage *dashboard=nullptr;
    QStackedWidget *pages=new QStackedWidget;
    QButtonGroup *tabs=new QButtonGroup(this);
    QList<QPushButton*> devices;
    QVBoxLayout *deviceList=new QVBoxLayout;
    std::array<QPushButton*,2> workspaces{};
    QPushButton *theme=new QPushButton, *pause=new QPushButton("暂停显示"), *toggle=new QPushButton;
    QPushButton *mode=new QPushButton, *remove=new QPushButton("移除"), *edit=new QPushButton("连接设置");
    QLabel *badge=label({},"demo"), *details=label({},"muted");
    QLabel *status=label({},"muted");
    QLabel *indicator=label({},"live");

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
        auto *side=new QFrame;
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
        auto *listArea=new QScrollArea;
        listArea->setFrameShape(QFrame::NoFrame);
        listArea->setMaximumHeight(230);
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
        for(int i=0;i<2;++i) {
            auto *b=workspaces[i]=choice(i?"▦   雷达点云":"▦   ADC 转发联调",QString("workspace%1").arg(i),"side");
            tree->addWidget(b);
            connect(b,&QPushButton::clicked,this,[this,i]{workspace=i; navigate(2);});
        }
        tree->addStretch();
        tree->addSpacing(10);
        details->setWordWrap(true);
        details->setTextFormat(Qt::PlainText);
        details->setObjectName("connectionDetails");
        tree->addWidget(details);
        auto *manage=new QHBoxLayout;
        manage->addWidget(edit,1);
        manage->addWidget(remove);
        tree->addLayout(manage);
        tree->addWidget(toggle);
        tree->addWidget(mode);
        mode->setToolTip("切换数据源将重置当前页面和仪表盘布局，已连接的设备仍会在后台采集。");
        mode->setObjectName("switchSource");
        edit->setObjectName("editDevice");
        remove->setObjectName("removeDevice");
        connect(add,&QPushButton::clicked,this,[this]{login(-1);});
        connect(edit,&QPushButton::clicked,this,[this]{login(current);});
        connect(remove,&QPushButton::clicked,this,[this]{removeDevice();});
        connect(mode,&QPushButton::clicked,this,[this]{switchMode(!live);});
        auto *main=new QVBoxLayout;
        main->setSpacing(0);
        split->addLayout(main,1);
        auto *toolbar=new QFrame;
        toolbar->setObjectName("toolbar");
        main->addWidget(toolbar);
        auto *bar=new QHBoxLayout(toolbar);
        bar->setContentsMargins(6,1,10,1);
        const QStringList names{"设备总览","进程","仪表盘"};
        for(int i=0;i<3;++i) {
            auto *b=choice(names[i],QString("nav%1").arg(i),"nav");
            tabs->addButton(b,i);
            bar->addWidget(b);
        }
        connect(tabs,&QButtonGroup::idClicked,this,[this](int i){navigate(i);});
        bar->addStretch();
        bar->addWidget(badge);
        bar->addSpacing(6);
        bar->addWidget(indicator);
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
        bottom->addWidget(label("EmbWave   v0.1  ·  M3","muted"));
        outer->addWidget(foot);

        auto *file=w->menuBar()->addMenu("文件");
        file->addAction("添加 SSH 设备",add,&QPushButton::click)->setShortcut(QKeySequence("Ctrl+N"));
        file->addAction("退出",w,&QWidget::close);
        auto *view=w->menuBar()->addMenu("视图");
        for(int i=0;i<3;++i) {
            auto *a=view->addAction(names[i],this,[this,i]{navigate(i);});
            a->setShortcut(QKeySequence(QString("Ctrl+%1").arg(i+1)));
        }
        view->addSeparator();
        view->addAction("切换深浅主题",theme,&QPushButton::click);
        view->addAction("暂停 / 继续显示",pause,&QPushButton::click);
        auto *help=w->menuBar()->addMenu("帮助");
        help->addAction("关于 EmbWave",w,[w]{
            QMessageBox::information(w,"EmbWave","V0.1 · M3    Linux 实时监控\n\n通过 SSH / SFTP 临时部署采集器，每秒接收一次快照。"
                "\n离线演示使用独立的模拟数据。暂停仅冻结显示。\n凭据只在会话中使用，仪表盘布局在本次会话内有效。");
        });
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
            displayed=source.snapshot();
            render();
        });
        applyTheme(testing || settings.value("dark",true).toBool());
        if(!testing) loadProfiles();
        switchMode(!sessions.isEmpty());
        connect(&timer,&QTimer::timeout,this,[this]{
            if(live) return;
            source.advance();
            if(!pause->isChecked()) {sync(); render();}
        });
        timer.start(1000);
    }

    void resetPages() {
        while(pages->count()) delete pages->widget(0);
        pages->addWidget(overview=new OverviewPage);
        pages->addWidget(process=new ProcessPage);
        pages->addWidget(dashboard=new DashboardPage);
        overview->changeDevice=[this](int i){chooseDevice(i);};
        overview->showProcess=[this](int pid){navigate(1); if(pid) process->selectProcess(pid);};
        process->addToDashboard=[this](int i,const Process &p){
            navigate(2);
            dashboard->addProcess(i,p);
        };
    }

    void sync() {
        if(!live) { displayed=source.snapshot(); return; }
        displayed.devices.clear();
        displayed.seconds=0;
        for(auto *s:sessions) displayed.devices.append(s->device());
    }

    void switchMode(bool real, int index=0) {
        live=real && !sessions.isEmpty();
        current=live ? index : 0;
        workspace=0;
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
        workspaces[0]->setText(live?"▦   实时监控":"▦   ADC 转发联调");
        workspaces[1]->setText(live?"▦   进程联调":"▦   雷达点云");
        toggle->setObjectName(live?"disconnectLive":"disconnectDemo");
        mode->setText(live?"进入离线演示":"返回实机设备");
        mode->setVisible(!sessions.isEmpty());
        edit->setVisible(live);
        remove->setVisible(live);
        badge->setText(live?"SSH   实机":"模拟数据");
        badge->setObjectName(live?"live":"demo");
        badge->style()->unpolish(badge);
        badge->style()->polish(badge);
        window->setWindowTitle(live?"EmbWave    ·    Linux 设备监控    /    SSH":"EmbWave    ·    Linux 设备监控    /    离线演示");
        resetPages();
        navigate(0);
    }

    void loadProfiles() {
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
            p.reconnect=settings.value("reconnect",true).toBool();
            if(!p.host.isEmpty() && p.port && !p.user.isEmpty()) sessions.append(makeSession(p));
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
            settings.setValue("host",p.host);
            settings.setValue("port",p.port);
            settings.setValue("user",p.user);
            settings.setValue("alias",p.alias);
            settings.setValue("key",p.privateKey);
            settings.setValue("dir",p.remoteDir);
            settings.setValue("interface",p.interfaceName);
            settings.setValue("reconnect",p.reconnect);
        }
        settings.endArray();
        settings.sync();
    }

    QString hostKey(const Profile &p) const {
        return "trustedHosts/"+QString::fromLatin1(p.endpoint().toUtf8().toHex());
    }

    Session *makeSession(const Profile &p) {
        auto *session=new Session(p,this);
        session->changed=[this]{
            if (!live) {
                mode->setText(QString("返回实机设备 · %1 台在线").arg(std::count_if(
                    sessions.cbegin(),sessions.cend(),[](auto *entry){return entry->device().online;})));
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
            delete sessions[index];
            sessions[index]=makeSession(p);
        }
        saveProfiles();
        switchMode(true,index);
        sessions[index]->start(std::move(input->secret),testing?QString():settings.value(hostKey(p)).toString());
    }

    void removeDevice() {
        auto *s=sessions.at(current);
        if(s->active()) return;
        if(QMessageBox::question(window,"移除设备","移除所选设备的本地配置及已记录的指纹？本次仪表盘布局将重置。",
                                 QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        if(!testing) settings.remove(hostKey(s->profile()));
        delete sessions.takeAt(current);
        saveProfiles();
        switchMode(!sessions.isEmpty());
    }

    void applyTheme(bool value) {
        dark=value;
        setColors(dark);
        theme->setText(dark?"浅色主题":"深色主题");
        if(!qApp->property("testMode").toBool()) settings.setValue("dark",dark);
    }
    void navigate(int i) {
        tabs->button(i)->setChecked(true);
        pages->setCurrentIndex(i);
        render();
    }
    void chooseDevice(int i) {
        current=i;
        navigate(pages->currentIndex()==2 ? 0 : pages->currentIndex());
    }
    void render() {
        const int page=pages->currentIndex();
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
            b->setText(shortText(d.name)+"\n"+shortText(live?sessions[i]->state():(connected?d.ip:QStringLiteral("已离线"))));
            b->setToolTip(live?sessions[i]->profile().endpoint():d.ip);
            b->setChecked(i==current && page!=2);
            online+=int(connected);
        }
        for(int i=0;i<2;++i) workspaces[i]->setChecked(page==2 && i==workspace);
        const auto &dev=displayed.devices.at(current);
        auto *s=live?sessions.at(current):nullptr;
        const auto state=live?s->state():QStringLiteral("离线演示");
        const bool active=live && s->active();
        toggle->setText(live?(active?(s->device().online?"断开连接":"取消连接"):"连接设备"):
                        (dev.online?"断开 ":"重连 ")+dev.name);
        toggle->setEnabled(live?state!="正在断开":!pause->isChecked());
        edit->setEnabled(!active);
        remove->setEnabled(!active);
        details->setText(live?(s->profile().host+"\n"+state):QStringLiteral("演示控制"));
        indicator->setText(pause->isChecked()?"已暂停":live && !online?"未连接":"●  1 s");
        auto message=pause->isChecked()?QStringLiteral("画面暂停，后台持续采样"):QStringLiteral("采样周期 1 s");
        if(live && !pause->isChecked() && dev.online)
            message=QString("1 s    |    采集器 PID %1    |    采样 %2 ms    |    帧 %3")
                .arg(dev.collectorPid).arg(dev.sampleMs,0,'f',1).arg(dev.sequence);
        status->setText(QString("%1    |    %2 / %3 台在线    |    %4").arg(state).arg(online)
                        .arg(displayed.devices.size()).arg(message));
        status->setToolTip(status->text());
        window->setProperty("liveOnline",live && s->device().online);
        window->setProperty("collectorPid",dev.collectorPid);
        window->setProperty("liveSession",dev.sessionId);
        window->setProperty("liveSeq",qulonglong(dev.sequence));
        window->setProperty("connectionState",state);
        if(page==0) overview->refresh(displayed,current);
        else if(page==1) process->refresh(displayed,current);
        else dashboard->refresh(displayed,workspace);
    }
};

Window::Window() : ui_(new Impl(this)) {}
} // namespace monitor
