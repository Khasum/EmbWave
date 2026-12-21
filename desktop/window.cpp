#include "window.h"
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
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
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
        QPushButton#primary, QPushButton#processAdd, QPushButton#editDashboard { border-color:%3; color:%3; }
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
    DemoSource source;
    Snapshot displayed;
    QTimer timer;
    int current=0, workspace=0;
    bool dark=true;
    QSettings settings{QSettings::IniFormat,QSettings::UserScope,"EmbWave","desktop"};
    OverviewPage *overview=new OverviewPage;
    ProcessPage *process=new ProcessPage;
    DashboardPage *dashboard=new DashboardPage;
    QStackedWidget *pages=new QStackedWidget;
    QButtonGroup *tabs=new QButtonGroup(this);
    std::array<QPushButton*,3> devices{};
    std::array<QPushButton*,2> workspaces{};
    QPushButton *theme=new QPushButton, *pause=new QPushButton("暂停显示"), *toggle=new QPushButton;
    QLabel *status=label({},"muted");
    QLabel *indicator=label({},"live");

    explicit Impl(Window *w):QObject(w) {
        w->setWindowTitle("EmbWave    ·    Linux 设备监控    /    离线演示");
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
        tree->addWidget(label("设备","section"));
        for(int i=0;i<3;++i) {
            auto *b=devices[i]=choice({},QString("device%1").arg(i),"side");
            b->setIconSize(QSize(12,12));
            tree->addWidget(b);
            connect(b,&QPushButton::clicked,this,[this,i]{chooseDevice(i);});
        }
        tree->addSpacing(12);
        tree->addWidget(label("工作区","section"));
        for(int i=0;i<2;++i) {
            auto *b=workspaces[i]=choice(i?"▦   雷达点云":"▦   ADC 转发联调",QString("workspace%1").arg(i),"side");
            tree->addWidget(b);
            connect(b,&QPushButton::clicked,this,[this,i]{workspace=i; navigate(2);});
        }
        tree->addStretch();
        tree->addWidget(label("演示控制","muted"));
        toggle->setObjectName("disconnectDemo");
        tree->addWidget(toggle);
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
        bar->addWidget(label("模拟数据","demo"));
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
        pages->addWidget(overview);
        pages->addWidget(process);
        pages->addWidget(dashboard);
        content->addWidget(pages);
        auto *foot=new QFrame;
        foot->setObjectName("status");
        auto *bottom=new QHBoxLayout(foot);
        bottom->setContentsMargins(12,4,12,4);
        bottom->addWidget(status,1);
        bottom->addWidget(label("EmbWave   v0.1  ·  M1","muted"));
        outer->addWidget(foot);

        auto *file=w->menuBar()->addMenu("文件");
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
        help->addAction("关于离线演示",w,[w]{
            QMessageBox::information(w,"EmbWave","V0.1 · M1 离线演示\n\n三台模拟设备每秒更新，界面未连接任何主机。"
                "\n点击设备切换来源，使用侧栏模拟断线。\n切换到仪表盘可编辑指标，本次会话内有效。");
        });
        connect(theme,&QPushButton::clicked,this,[this]{applyTheme(!dark);});
        connect(pause,&QPushButton::toggled,this,[this](bool frozen){
            pause->setText(frozen?"继续显示":"暂停显示");
            toggle->setDisabled(frozen);
            if(!frozen) displayed=source.snapshot();
            render();
        });
        connect(toggle,&QPushButton::clicked,this,[this]{
            source.setOnline(current,!source.snapshot().devices.at(current).online);
            displayed=source.snapshot();
            render();
        });
        overview->changeDevice=[this](int i){chooseDevice(i);};
        overview->showProcess=[this](int pid){navigate(1); if(pid) process->selectProcess(pid);};
        process->addToDashboard=[this](int i,const Process &p){
            navigate(2);
            dashboard->addProcess(i,p);
        };
        applyTheme(qApp->property("testMode").toBool()?true:settings.value("dark",true).toBool());
        displayed=source.snapshot();
        navigate(0);
        connect(&timer,&QTimer::timeout,this,[this]{
            source.advance();
            if(!pause->isChecked()) {displayed=source.snapshot(); render();}
        });
        timer.start(1000);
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
        for(int i=0;i<3;++i) {
            const auto &d=displayed.devices.at(i);
            auto *b=devices[i];
            if (b->icon().isNull() || b->property("online").toBool()!=d.online) {
                b->setIcon(deviceIndicator(d.online));
                b->setProperty("online",d.online);
            }
            b->setText(d.name + "\n" + (d.online ? d.ip : QStringLiteral("已离线")));
            b->setChecked(i==current && page!=2);
            online+=int(d.online);
        }
        for(int i=0;i<2;++i) workspaces[i]->setChecked(page==2 && i==workspace);
        const auto &dev=displayed.devices.at(current);
        toggle->setText((dev.online?"断开 ":"重连 ")+dev.name);
        indicator->setText(pause->isChecked()?"已暂停":"●  1 s");
        status->setText(QString("离线演示    |    %1 / 3 台在线    |    %2").arg(online)
            .arg(pause->isChecked()?"画面暂停，后台持续采样":"采样周期 1 s"));
        if(page==0) overview->refresh(displayed,current);
        else if(page==1) process->refresh(displayed,current);
        else dashboard->refresh(displayed,workspace);
    }
};

Window::Window() : ui_(new Impl(this)) {}
} // namespace monitor
