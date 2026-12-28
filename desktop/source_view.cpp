#include "source_view.h"
#include "source_index.h"

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPromise>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSplitter>
#include <QSyntaxHighlighter>
#include <QStyle>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QThreadPool>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace monitor {
namespace {

constexpr qsizetype maxFileSize=8*1024*1024;
QString hexAddress(quint64 address) { return "0x"+QString::number(address,16); }
QString shortPath(const QString &path) { return path.section('/',-1); }

QLabel *plain(const QString &name)
{
    auto *l=new QLabel;
    l->setTextFormat(Qt::PlainText);
    l->setObjectName(name);
    l->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    return l;
}

QPushButton *button(const QString &text,const QString &id)
{
    auto *b=new QPushButton(text);
    b->setObjectName(id);
    return b;
}

QVBoxLayout *column(QWidget *parent)
{
    auto *layout=new QVBoxLayout(parent);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(4);
    return layout;
}

class Syntax final : public QSyntaxHighlighter {
    QWidget *editor_;
    const QRegularExpression token_{
        R"rx(//.*|"(?:\\.|[^"\\])*"|#\s*\w+|\b(?:auto|bool|class|const|constexpr|double|enum|extern|float|int|long|namespace|short|signed|static|struct|template|typedef|typename|u?int\d+_t|unsigned|using|void|volatile|size_t)\b|\b(?:if|else|for|return|while|switch|case|break|continue|true|false|nullptr)\b|\b\w+(?=\s*\()|\b(?:0x[\da-fA-F]+|\d+)\b)rx"};
    void highlightBlock(const QString &s) override
    {
        if (s.size()>8192) return;
        const bool dark=editor_->palette().base().color().lightness()<128;
        auto it=token_.globalMatch(s);
        while (it.hasNext()) {
            const auto hit=it.next();
            const auto word=hit.capturedView();
            QColor ink=dark ? QColor("#77c9ff") : QColor("#00599c");
            if (word.startsWith(u"//")) ink=dark ? QColor("#8cc878") : QColor("#368035");
            else if (word.startsWith('"')) ink=dark ? QColor("#ffc48a") : QColor("#a34503");
            else if (word.at(0).isDigit()) ink=dark ? QColor("#96dbc0") : QColor("#087563");
            else if (word=="return" || word=="if" || word=="else" || word=="for" || word=="while")
                ink=dark ? QColor("#d9a8ef") : QColor("#8c3d9d");
            else if (hit.capturedEnd()<s.size() && s.at(hit.capturedEnd())=='(')
                ink=dark ? QColor("#f1da81") : QColor("#745f14");
            setFormat(int(hit.capturedStart()),int(hit.capturedLength()),ink);
        }
    }
public:
    explicit Syntax(QPlainTextEdit *editor) : QSyntaxHighlighter(editor->document()),editor_(editor) {}
};

struct LineMark {
    QStringList tags,details;
    bool selected=false,active=false;

    QString label() const {
        return tags.size()<=3 ? tags.join("") : tags.front()+"+"+QString::number(tags.size()-1);
    }
};

class Editor final : public QPlainTextEdit {
    QWidget *gutter_=new QWidget(this);
    Syntax *syntax_=new Syntax(this);
    QMap<int,QList<quint64>> addresses_;
    QMap<int,LineMark> marks_;
    int markWidth_=18;

    void margin()
    {
        const auto width=markWidth_+10+fontMetrics().horizontalAdvance(QString::number(blockCount()));
        setViewportMargins(width,0,0,0);
        gutter_->setGeometry(contentsRect().x(),contentsRect().y(),width,contentsRect().height());
    }
    bool eventFilter(QObject *obj,QEvent *event) override
    {
        if (obj!=gutter_) return QPlainTextEdit::eventFilter(obj,event);
        if (event->type()==QEvent::ToolTip) {
            auto *help=static_cast<QHelpEvent*>(event);
            const auto block=cursorForPosition({0,help->pos().y()}).block();
            auto found=marks_.constFind(block.blockNumber()+1);
            if (found==marks_.cend() || help->pos().y()>=blockBoundingGeometry(block).translated(contentOffset()).bottom())
                return false;
            QToolTip::showText(help->globalPos(),Qt::convertFromPlainText(found->details.join('\n')),gutter_);
            return true;
        }
        if (event->type()==QEvent::MouseButtonPress) {
            auto *mouse=static_cast<QMouseEvent*>(event);
            if (mouse->button()!=Qt::LeftButton) return true;
            const auto pos=mouse->position();
            const auto block=cursorForPosition({0,int(pos.y())}).block();
            if (!block.isValid()) return true;
            const auto bounds=blockBoundingGeometry(block).translated(contentOffset());
            if (pos.y()>=bounds.top() && pos.y()<bounds.bottom()) {
                setTextCursor(QTextCursor(block));
                preview(pos.x()<markWidth_ && addresses_.contains(block.blockNumber()+1));
            }
            return true;
        }
        if (event->type()!=QEvent::Paint) return false;
        QPainter p(gutter_);
        p.fillRect(gutter_->rect(),palette().window());
        const auto line=textCursor().blockNumber()+1;
        auto block=firstVisibleBlock();
        int y=qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
        while (block.isValid() && y<gutter_->height()) {
            const auto n=block.blockNumber()+1;
            int h=qRound(blockBoundingRect(block).height());
            p.setPen(n==line ? palette().text().color() : palette().placeholderText().color());
            p.drawText(0,y,gutter_->width()-7,h,Qt::AlignRight|Qt::AlignVCenter,QString::number(n));
            if (addresses_.contains(n)) {
                const bool dark=palette().window().color().lightness()<128;
                const auto mark=marks_.constFind(n);
                if (mark!=marks_.cend()) {
                    const QColor accent=mark->active ? QColor(dark?"#36e693":"#007145") :
                                                          QColor(dark?"#62ccff":"#005fa5");
                    const QRect area(1,y+1,markWidth_-2,h-2);
                    p.setPen(accent);
                    p.setBrush(mark->selected ? QBrush(accent) : Qt::NoBrush);
                    p.drawRoundedRect(area.adjusted(0,0,-1,-1),3,3);
                    if (mark->selected) p.setPen(dark ? QColor("#102233") : QColor(Qt::white));
                    p.drawText(area,Qt::AlignCenter,mark->label());
                } else {
                    const int x=markWidth_/2,center=y+h/2;
                    p.setPen(addresses_.value(n).size()>1 ? QColor(dark?"#e4a637":"#ac5700") : palette().link().color());
                    p.setBrush(Qt::NoBrush);
                    p.drawPolygon(QPolygon{{x,center-4},{x+4,center},{x,center+4},{x-4,center}});
                }
            }
            y+=h;
            block=block.next();
        }
        return true;
    }
    void resizeEvent(QResizeEvent *e) override { QPlainTextEdit::resizeEvent(e); margin(); }
    void changeEvent(QEvent *event) override
    {
        QPlainTextEdit::changeEvent(event);
        if (event->type()==QEvent::PaletteChange) syntax_->rehighlight();
        if (event->type()==QEvent::FontChange) margin();
    }
public:
    std::function<void(bool)> preview;
    Editor()
    {
        setObjectName("sourceCode");
        setReadOnly(true);
        setUndoRedoEnabled(false);
        setLineWrapMode(NoWrap);
        setStyleSheet("QPlainTextEdit {font: 14px 'Consolas', 'Microsoft YaHei UI', monospace;}");
        setTabStopDistance(fontMetrics().horizontalAdvance(' ')*4);
        gutter_->setObjectName("sourceGutter");
        gutter_->setToolTip("点击菱形设置采集点，橙色菱形需选择指令。点击行号查看汇编。\n字母对应采集点，绿色表示正在采集，实心表示当前选择。");
        gutter_->setCursor(Qt::PointingHandCursor);
        gutter_->installEventFilter(this);
        connect(this,&QPlainTextEdit::blockCountChanged,this,[this]{margin();});
        connect(this,&QPlainTextEdit::updateRequest,this,[this]{gutter_->update();});
        connect(this,&QPlainTextEdit::cursorPositionChanged,this,[this]{
            QTextEdit::ExtraSelection sel;
            sel.cursor=textCursor();
            sel.cursor.clearSelection();
            sel.format.setProperty(QTextFormat::FullWidthSelection,true);
            sel.format.setBackground(palette().highlight());
            setExtraSelections({sel});
            gutter_->update();
        });
        margin();
    }
    void setSource(const QString &s,const QMap<int,QList<quint64>> &map)
    {
        addresses_=map;
        setPlainText(s);
        gutter_->update();
    }
    void setMarks(QMap<int,LineMark> marks)
    {
        marks_=std::move(marks);
        int width=18;
        for (auto i=marks_.cbegin();i!=marks_.cend();++i)
            width=std::max(width,fontMetrics().horizontalAdvance(i->label())+6);
        if (width!=markWidth_) {
            markWidth_=width;
            margin();
        }
        gutter_->update();
    }
};

// An in-flight transport owns its config and never accesses a widget or a live
// Session. Cancellation stops subsequent requests, including after target changes.
template<typename Result,typename Job,typename Complete>
QFutureWatcher<Result> *background(QWidget *owner,Job job,Complete complete)
{
    auto *watcher=new QFutureWatcher<Result>(owner);
    auto promise=std::make_shared<QPromise<Result>>();
    promise->start();
    QObject::connect(watcher,&QFutureWatcher<Result>::finished,owner,
        [watcher,complete=std::move(complete)]{
            watcher->deleteLater();
            if (!watcher->isCanceled()) complete(watcher->result());
        });
    watcher->setFuture(promise->future());
    QThreadPool::globalInstance()->start([promise,job=std::move(job)]{
        if (!promise->isCanceled()) promise->addResult(job(*promise));
        promise->finish();
    });
    return watcher;
}

source::Index loadIndex(const SourceFetch &fetch,const QString &exe,const QString &debug,const QString &id,
                        const QPromise<source::Index> &promise)
{
    source::Tables input;
    QStringList notes;
    bool stale=false;
    qsizetype budget=64*1024*1024;
    auto get=[&](SourceOp op,const QString &file,QByteArray &into,const QString &part) {
        if (stale || promise.isCanceled()) return;
        auto reply=fetch({op,file,{},id});
        stale=reply.stale;
        if (!reply.error.isEmpty()) notes<<part+" · "+reply.error.left(200);
        else if (reply.data.size()>budget) notes<<part+" · 超过 64 MiB 合计预算";
        else { budget-=reply.data.size(); into=std::move(reply.data); }
    };
    get(SourceOp::DecodedLines,debug,input.decoded,"行表");
    if (!input.decoded.isEmpty()) {
        get(SourceOp::Units,debug,input.units,"编译目录");
        get(SourceOp::Segments,exe,input.segments,"加载段");
        get(SourceOp::Disassembly,exe,input.disassembly,"汇编");
        get(SourceOp::RawLines,debug,input.raw,"文件摘要");
    }
    if (promise.isCanceled()) return {};
    if (stale) {
        source::Index invalid;
        invalid.note="目标模块或调试文件已更换，请核对 Build ID 并重新选择进程。";
        return invalid;
    }
    auto result=source::parse(input);
    if (!result.note.isEmpty()) notes<<result.note;
    if (result.files.isEmpty() && notes.isEmpty()) notes<<"未找到 DWARF 行表，请核对调试文件和目标机 binutils。";
    result.note=notes.join("  /  ");
    return result;
}

struct Roots {
    QString build,local,remote;
    bool useRemote=false;
};

struct Text {
    QString content,localFile,status,error;
    QByteArray contentDigest;
    bool conflict=false;
};

Text readText(const SourceFetch &fetch,const Roots &root,const QString &path,
              const QByteArray &md5,const QPromise<Text> &promise)
{
    Text result;
    const QString rel=source::relative(path,root.build);
    const auto remote=root.remote.isEmpty() ? QString() : QDir::cleanPath(root.remote+"/"+rel);
    if (rel.isEmpty()) { result.error="该文件不在编译根目录内，请修改映射。"; return result; }
    QByteArray bytes;
    if (root.useRemote) {
        auto reply=fetch({SourceOp::ReadFile,remote,root.remote});
        if (!reply.error.isEmpty()) { result.error=reply.error; return result; }
        bytes=std::move(reply.data);
    } else {
        result.localFile=source::localPath(root.local,rel);
        QFile file(result.localFile);
        if (result.localFile.isEmpty() || !file.open(QIODevice::ReadOnly)) {
            result.error="本地文件不存在、路径越界或不可读。请检查目录映射。";
            return result;
        }
        bytes=file.read(maxFileSize+1);
        if (file.error()!=QFileDevice::NoError) { result.error="读取本地文件失败"; return result; }
    }
    if (bytes.size()>maxFileSize || bytes.count('\n')>150000 || bytes.contains('\0')) {
        result.error="仅预览不超过 8 MiB、15 万行的文本源码。";
        return result;
    }
    for (qsizetype start=0;start<bytes.size();) {
        const auto end=bytes.indexOf('\n',start);
        if ((end<0 ? bytes.size() : end)-start>65536) {
            result.error="源码存在超过 64 KiB 的单行，无法预览。";
            return result;
        }
        if (end<0) break;
        start=end+1;
    }
    result.content=QString::fromUtf8(bytes);
    result.contentDigest=QCryptographicHash::hash(bytes,QCryptographicHash::Sha256);
    if (!md5.isEmpty()) {
        result.conflict=QCryptographicHash::hash(bytes,QCryptographicHash::Md5)!=md5;
        result.status=result.conflict ? "与构建摘要不一致" : "源码已验证 · DWARF";
    } else {
        result.status="构建未验证 · 无摘要";
        if (!root.useRemote && !remote.isEmpty() && !promise.isCanceled()) {
            const auto digest=fetch({SourceOp::Digest,remote,root.remote});
            if (digest.error.isEmpty() && digest.data.trimmed().size()==64) {
                result.conflict=result.contentDigest.toHex()!=digest.data.trimmed();
                result.status=result.conflict ? "本地与远端源码不一致" : "两端一致 · 构建未验证";
            } else result.status="构建未验证 · 远端不可核对";
        }
    }
    return result;
}

} // namespace

struct SourceView::Impl {
    SourceView *view;
    QSettings settings{QSettings::IniFormat,QSettings::UserScope,"EmbWave","desktop"};
    QString key,exe,debug,buildId,current,localFile;
    SourceFetch fetch;
    source::Index index;
    Roots roots;
    bool conflict=false,loading=false;
    struct Binding {
        SourcePoint point;
        QString localFile;
        QByteArray digest;
    };
    QList<SourceMark> marks;
    QString selected;
    QList<Binding> bindings;
    QByteArray contentDigest;
    bool armed=false;
    QFutureWatcher<source::Index> *indexJob=nullptr;
    QFutureWatcher<Text> *textJob=nullptr;
    QFileSystemWatcher changed;
    std::unique_ptr<QTemporaryDir> temp;
    QTreeWidget *tree=new QTreeWidget, *assembly=new QTreeWidget;
    QLabel *title=plain("sourceTitle"), *badge=plain("sourceVerification"), *status=plain("sourceStatus");
    QPushButton *mapping=button("映射源码","sourceMapping"), *reload=button("刷新","sourceReload");
    QPushButton *external=button("VS Code ↗","sourceExternal"), *showAsm=button("汇编","sourceShowAsm");
    QPushButton *setPointButton=button("设采集点","sourceSetPoint");
    QComboBox *candidates=new QComboBox;
    QLineEdit *search=new QLineEdit;
    Editor *code=new Editor;
    QMap<QString,QTreeWidgetItem*> leaves;
    int requestedLine=0,displayedLine=0;
    quint64 generation=0;

    explicit Impl(SourceView *owner):view(owner)
    {
        view->setObjectName("sourceView");
        auto *layout=column(view);
        auto *split=new QSplitter;
        split->setObjectName("sourcePanes");
        layout->addWidget(split,1);
        auto *explorer=new QWidget;
        auto *list=column(explorer);
        auto *head=new QHBoxLayout;
        head->addWidget(new QLabel("源码"),1);
        head->addWidget(mapping);
        list->addLayout(head);
        tree->setObjectName("sourceFiles");
        tree->setHeaderHidden(true);
        tree->setUniformRowHeights(true);
        tree->setIndentation(12);
        tree->setMinimumWidth(80);
        tree->setTextElideMode(Qt::ElideMiddle);
        list->addWidget(tree);
        auto *right=new QWidget;
        auto *main=column(right);
        auto *bar=new QHBoxLayout;
        title->setMinimumWidth(65);
        bar->addWidget(title,1);
        search->setObjectName("sourceSearch");
        search->setPlaceholderText("查找 / :行号");
        search->setToolTip("输入文字按 Enter 查找下一处，输入 :127 跳转到第 127 行");
        search->setClearButtonEnabled(true);
        search->setMaximumWidth(140);
        search->setMinimumWidth(62);
        bar->addWidget(search);
        bar->addWidget(reload);
        bar->addWidget(external);
        main->addLayout(bar);
        auto *details=new QSplitter(Qt::Vertical);
        main->addWidget(details,1);
        details->addWidget(code);
        assembly->setObjectName("sourceAssembly");
        assembly->setColumnCount(4);
        assembly->setHeaderLabels({"链接地址","文件偏移","指令","源位置"});
        assembly->setRootIsDecorated(false);
        assembly->setUniformRowHeights(true);
        assembly->setMinimumHeight(66);
        assembly->setStyleSheet("QTreeWidget { font:13px 'Consolas','Microsoft YaHei UI'; }");
        assembly->header()->setStretchLastSection(false);
        assembly->setColumnWidth(0,94);
        assembly->setColumnWidth(1,82);
        assembly->setColumnWidth(3,120);
        assembly->header()->setSectionResizeMode(2,QHeaderView::Stretch);
        assembly->setToolTip("双击指令反查源码行。地址是 ELF 链接地址，不是运行时虚拟地址。");
        details->addWidget(assembly);
        details->setCollapsible(0,false);
        details->setSizes({285,120});
        assembly->hide();
        auto *bottom=new QHBoxLayout;
        candidates->setObjectName("sourceCandidates");
        candidates->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        candidates->setMinimumContentsLength(8);
        bottom->addWidget(badge,1);
        bottom->addWidget(candidates);
        showAsm->setCheckable(true);
        bottom->addWidget(showAsm);
        bottom->addWidget(setPointButton);
        main->addLayout(bottom);
        split->addWidget(explorer);
        split->addWidget(right);
        split->setStretchFactor(1,1);
        split->setCollapsible(1,false);
        split->setSizes({158,565});
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(status);
        code->preview=[this](bool mark) {
            if (mark && setPointButton->isEnabled()) requestPoint();
            else {
                showAsm->setChecked(true);
                selectLine();
            }
        };
        connect(setPointButton,&QPushButton::clicked,owner,[this]{requestPoint();});
        connect(mapping,&QPushButton::clicked,owner,[this]{configure();});
        connect(reload,&QPushButton::clicked,owner,[this]{
            if (index.files.isEmpty()) acquire();
            else open(current,code->textCursor().blockNumber()+1);
        });
        connect(external,&QPushButton::clicked,owner,[this]{openIde();});
        connect(tree,&QTreeWidget::currentItemChanged,owner,[this](QTreeWidgetItem *row){
            if (row && row->data(0,Qt::UserRole).isValid()) open(row->data(0,Qt::UserRole).toString());
        });
        connect(showAsm,&QPushButton::toggled,owner,[this,details](bool show){
            assembly->setVisible(show);
            if (show) { details->setSizes({240,120}); renderInstructions(); }
        });
        connect(candidates,&QComboBox::currentIndexChanged,owner,[this]{
            if (!candidates->currentData().isValid()) {
                refreshPoint();
                if (candidates->count()>1) notify("此行有多个候选地址，请明确选择一条指令。");
                if (showAsm->isChecked()) renderInstructions();
                return;
            }
            if (!showAsm->isChecked()) showAsm->setChecked(true);
            else renderInstructions();
            refreshPoint();
        });
        connect(assembly,&QTreeWidget::itemDoubleClicked,owner,[this](QTreeWidgetItem *row){
            if (row->data(2,Qt::UserRole).isValid()) {
                candidates->setCurrentIndex(row->data(2,Qt::UserRole).toInt());
                return;
            }
            const auto path=row->data(0,Qt::UserRole).toString();
            const auto number=row->data(1,Qt::UserRole).toInt();
            if (path.isEmpty() || !number) { notify("此指令没有可确认的源码位置"); return; }
            if (path!=current) {
                QSignalBlocker guard(tree);
                tree->setCurrentItem(leaves.value(path));
                open(path,number);
            } else if (!conflict) jump(number);
        });
        connect(search,&QLineEdit::returnPressed,owner,[this]{
            const QString query=search->text();
            if (query.startsWith(':') && query.mid(1).toInt()>0) { jump(query.mid(1).toInt()); return; }
            if (!query.isEmpty() && !code->find(query)) {
                const auto next=code->document()->find(query);
                if (next.isNull()) notify("未找到匹配文本");
                else code->setTextCursor(next);
            }
        });
        connect(code,&QPlainTextEdit::cursorPositionChanged,owner,[this]{
            if (displayedLine!=code->textCursor().blockNumber()+1) selectLine();
        });
        connect(&changed,&QFileSystemWatcher::fileChanged,owner,[this](const QString &path){
            if (!localFile.isEmpty() && localFile==path) {
                conflict=true;
                forgetFile();
                badge->setText("文件有变动 · 请刷新");
                external->setEnabled(false);
                selectLine();
            }
        });
        reset();
    }
    ~Impl() { cancel(); }

    void notify(const QString &s)
    {
        status->setText(s);
        status->setToolTip(Qt::convertFromPlainText(s));
    }
    std::optional<SourcePoint> candidate() const
    {
        if (loading || conflict || current.isEmpty() || buildId.isEmpty() || code->document()->isEmpty()
            || !candidates->currentData().isValid()) return {};
        const auto pc=candidates->currentData().toULongLong();
        const int line=code->textCursor().blockNumber()+1;
        if (!index.files.value(current).value(line).contains(pc)) return {};
        const auto op=index.code.constFind(pc);
        if (op==index.code.cend() || !op->fileOffset || op->text.isEmpty() ||
            op->text.startsWith('.') || op->text.startsWith("(bad)")) return {};
        return SourcePoint{current,line,pc,*op->fileOffset,op->text,!index.md5.value(current).isEmpty()};
    }
    const Binding *binding(const SourcePoint &p) const
    {
        for (const auto &b:bindings) if (b.point==p) return &b;
        return nullptr;
    }
    void forgetFile()
    {
        bindings.removeIf([this](const Binding &b){return b.point.path==current;});
    }
    void discardUnused()
    {
        bindings.removeIf([this](const Binding &b){
            return std::none_of(marks.cbegin(),marks.cend(),[&](const SourceMark &m){return m.point==b.point;});
        });
    }
    void refreshPoint()
    {
        const auto pos=candidate();
        QMap<int,LineMark> lines;
        QStringList here;
        bool activeHere=false;
        if (!conflict && !loading) for (const auto &m:std::as_const(marks)) {
            const auto &p=m.point;
            if (p.path!=current || !binding(p)) continue;
            auto &line=lines[p.line];
            const bool focus=m.tag==selected;
            if (focus) line.tags.prepend(m.tag);
            else line.tags.append(m.tag);
            line.selected|=focus;
            line.active|=m.active;
            line.details.append(QString("采集点 %1   ·   %2   ·   %3   %4")
                .arg(m.tag,m.active?"正在采集":"未挂载",hexAddress(p.pc),p.instruction));
            if (p==pos) {
                here.append(m.tag);
                activeHere|=m.active;
            }
        }
        code->setMarks(std::move(lines));
        setPointButton->setEnabled(!armed && pos && bool(view->pointRequested));
        setPointButton->setText(armed ? "采集中" : here.isEmpty() ? "设采集点" : "已选点");
        QString help;
        if (armed) help="请先在事件面板停止采集，再更换采集点";
        else if (conflict) help="源码版本冲突，请核对后刷新";
        else if (buildId.isEmpty()) help="需要可校验的目标 Build ID";
        else if (loading || code->document()->isEmpty()) help="请加载匹配的源码";
        else if (candidates->count()>1 && !candidates->currentData().isValid()) help="请先选择一条候选指令";
        else if (!pos) help="需要可解码的指令和可执行文件偏移";
        else help="仅选择位置。请在事件面板确认线程并开始采集";
        setPointButton->setToolTip(help);
        if (!pos) return;
        const auto state=here.isEmpty() ? QString("指令执行前") :
            QString("采集点 %1 · %2").arg(here.join("、"),activeHere?"正在采集":"未挂载");
        const auto warning=pos->verified ? QString() : QString("构建未验证 · ");
        notify(QString("%1:%2   ·   %3%4   ·   %5   %6")
               .arg(shortPath(current)).arg(pos->line).arg(warning,state,hexAddress(pos->pc),pos->instruction));
    }
    void requestPoint()
    {
        const auto pos=candidate();
        if (armed || !pos || !view->pointRequested) return;
        bindings.removeIf([&](const Binding &b){return b.point==*pos;});
        bindings.append(Binding{*pos,localFile,contentDigest});
        view->pointRequested(*pos);
        discardUnused();
    }
    bool canArm(const SourcePoint &p) const
    {
        const auto *b=binding(p);
        if (!b || b->digest.isEmpty() || (p.path==current && (conflict || loading || b->digest!=contentDigest))) return false;
        if (b->localFile.isEmpty()) return roots.useRemote;
        if (source::localPath(roots.local,source::relative(p.path,roots.build))!=b->localFile) return false;
        QFile file(b->localFile);
        if (!file.open(QIODevice::ReadOnly) || file.size()>maxFileSize) return false;
        const auto bytes=file.read(maxFileSize+1);
        return file.error()==QFileDevice::NoError && bytes.size()<=maxFileSize &&
               QCryptographicHash::hash(bytes,QCryptographicHash::Sha256)==b->digest;
    }
    void cancel()
    {
        ++generation;
        if (indexJob) indexJob->cancel();
        if (textJob) textJob->cancel();
        indexJob=nullptr;
        textJob=nullptr;
        loading=false;
    }
    void reset()
    {
        cancel();
        fetch={};
        index={};
        current.clear();
        marks.clear();
        selected.clear();
        bindings.clear();
        displayedLine=0;
        contentDigest.clear();
        armed=false;
        buildId.clear();
        conflict=false;
        roots={};
        key.clear();
        localFile.clear();
        if (!changed.files().isEmpty()) changed.removePaths(changed.files());
        leaves.clear();
        tree->clear();
        assembly->clear();
        title->setText("源码预览 · 只读");
        title->setToolTip({});
        search->clear();
        badge->clear();
        badge->setToolTip({});
        candidates->clear();
        code->setSource({},{});
        code->setPlaceholderText("请选择在线进程进入工作区。可在源码行设置硬件采集点。");
        for (auto *b:{mapping,reload,external,showAsm}) b->setEnabled(false);
        refreshPoint();
        notify("源码映射需要 DWARF 和设备端 readelf。选点后请在事件面板确认采集。");
    }
    void acquire()
    {
        if (!fetch) return;
        cancel();
        reload->setEnabled(false);
        title->setText(shortPath(exe)+" · 只读");
        title->setToolTip(Qt::convertFromPlainText("主程序 "+exe+"\n调试信息 "+debug+"\nBuild ID "+buildId));
        code->setPlaceholderText("正在解析源码行表与汇编…");
        notify("读取目标模块的行表、可执行加载段和指令…");
        indexJob=background<source::Index>(view,[f=fetch,e=exe,d=debug,id=buildId](const auto &p){
            return loadIndex(f,e,d,id,p);
        },[this,revision=generation](source::Index result){
            if (revision!=generation) return;
            indexJob=nullptr;
            reload->setEnabled(true);
            index=std::move(result);
            if (index.files.isEmpty()) {
                code->setPlaceholderText(index.note);
                notify(index.note);
                return;
            }
            roots.build=key.isEmpty() ? QFileInfo(index.firstFile).path() : settings.value(key+"build",QFileInfo(index.firstFile).path()).toString();
            roots.local=key.isEmpty() ? QString() : settings.value(key+"local").toString();
            roots.remote=key.isEmpty() ? QString() : settings.value(key+"remote").toString();
            roots.useRemote=!key.isEmpty() && settings.value(key+"useRemote",false).toBool();
            mapping->setEnabled(true);
            showAsm->setEnabled(true);
            QMap<QString,QTreeWidgetItem*> folders;
            for (auto it=index.files.cbegin();it!=index.files.cend();++it) {
                auto *parent=tree->invisibleRootItem();
                const QString path=it.key();
                const QString dir=path.section('/',0,-2);
                if (!dir.isEmpty()) {
                    if (!folders.contains(dir)) {
                        auto *group=new QTreeWidgetItem(parent,{dir});
                        group->setToolTip(0,Qt::convertFromPlainText(dir));
                        group->setIcon(0,tree->style()->standardIcon(QStyle::SP_DirIcon));
                        folders.insert(dir,group);
                    }
                    parent=folders.value(dir);
                }
                auto *row=new QTreeWidgetItem(parent,{shortPath(path)});
                row->setIcon(0,tree->style()->standardIcon(QStyle::SP_FileIcon));
                row->setToolTip(0,Qt::convertFromPlainText(path));
                row->setData(0,Qt::UserRole,path);
                leaves.insert(path,row);
            }
            tree->setCurrentItem(leaves.value(index.firstFile));
            tree->scrollToItem(tree->currentItem());
        });
    }
    void open(QString path,int line=0,std::optional<quint64> pc={})
    {
        cancel();
        if (!index.files.contains(path)) return;
        current=path;
        localFile.clear();
        contentDigest.clear();
        displayedLine=0;
        if (!changed.files().isEmpty()) changed.removePaths(changed.files());
        requestedLine=line>0 ? line : index.files.value(path).firstKey();
        loading=true;
        conflict=false;
        external->setEnabled(false);
        assembly->clear();
        { QSignalBlocker guard(candidates); candidates->clear(); }
        refreshPoint();
        code->setSource({},{});
        title->setText(shortPath(path)+" · 只读");
        title->setToolTip(Qt::convertFromPlainText(path+"\n调试信息 "+debug+"\nBuild ID "+buildId));
        badge->clear();
        if ((roots.useRemote ? roots.remote : roots.local).isEmpty()) {
            showPlaceholder("点击「映射源码」选择 Windows 项目目录或设备端 SSH 源码目录。");
            return;
        }
        notify("读取 "+path);
        code->setPlaceholderText("正在读取源码…");
        textJob=background<Text>(view,[f=fetch,r=roots,path,m=index.md5.value(path)](const auto &p){
            return readText(f,r,path,m,p);
        },[this,revision=generation,pc](const Text &result){
            if (revision!=generation) return;
            textJob=nullptr;
            if (!result.error.isEmpty()) { showPlaceholder(result.error); return; }
            localFile=result.localFile;
            contentDigest=result.contentDigest;
            if (!localFile.isEmpty()) changed.addPath(localFile);
            conflict=result.conflict;
            bindings.removeIf([this](const Binding &b){
                return b.point.path==current && (conflict || b.digest!=contentDigest || b.localFile!=localFile);
            });
            badge->setText(result.status);
            badge->setToolTip(result.status);
            code->setSource(result.content,conflict ? QMap<int,QList<quint64>>{} : index.files.value(current));
            code->setPlaceholderText("空文件");
            loading=false;
            external->setEnabled(!conflict && !result.content.isEmpty());
            jump(requestedLine,pc);
        });
    }
    void showPlaceholder(const QString &reason)
    {
        forgetFile();
        code->setPlaceholderText(reason+"\n\n"+current+"\n\n"+index.note);
        badge->setText("未关联源码");
        loading=false;
        selectLine();
        notify(reason);
    }
    void jump(int line,std::optional<quint64> pc={})
    {
        const auto block=code->document()->findBlockByNumber(line-1);
        if (line<=0 || !block.isValid()) {
            notify("当前源码没有此行，请检查版本和目录映射。");
            return;
        }
        code->setTextCursor(QTextCursor(block));
        code->centerCursor();
        selectLine(pc);
    }
    void selectLine(std::optional<quint64> pc={})
    {
        if (loading || current.isEmpty()) return;
        const int line=code->document()->isEmpty() ? requestedLine : code->textCursor().blockNumber()+1;
        displayedLine=line;
        const auto hits=index.files.value(current).value(line);
        QSignalBlocker guard(candidates);
        candidates->clear();
        assembly->clear();
        if (conflict) {
            candidates->addItem("位置已停用");
            notify("源码版本不一致或已变更。请刷新或更换映射，不能按当前行定位。");
            refreshPoint();
            return;
        }
        if (hits.size()>1) candidates->addItem(QString("选择候选 · %1").arg(hits.size()));
        if (hits.isEmpty()) candidates->addItem("无映射");
        for (auto pc:hits) candidates->addItem(hexAddress(pc),pc);
        if (!pc) for (const auto &m:std::as_const(marks)) {
            if (m.tag==selected && m.point.path==current && m.point.line==line && binding(m.point)) {
                pc=m.point.pc;
                break;
            }
        }
        if (pc && hits.contains(*pc)) candidates->setCurrentIndex(candidates->findData(*pc));
        candidates->setToolTip("DWARF 行表中的链接地址。多处候选需明确选择，行表本身不能保证可采集。");
        const QString prefix=QString("%1:%2   ·   ").arg(shortPath(current)).arg(line);
        if (hits.isEmpty()) notify(prefix+"此行无指令映射，不自动移至下一行。");
        else if (hits.size()>1) {
            notify(prefix+QString("%1 个候选地址，双击候选或从下拉框选择。").arg(hits.size()));
            if (showAsm->isChecked()) renderInstructions();
        }
        else {
            notify(prefix+(index.code.contains(hits.first()) ? QString("指令执行前预览") :
                index.note.isEmpty() ? "未核实指令边界，仅显示行表" : index.note));
            if (showAsm->isChecked()) renderInstructions();
        }
        refreshPoint();
        if (!index.note.isEmpty()) status->setToolTip(Qt::convertFromPlainText(status->text()+"\n"+index.note));
    }
    void renderInstructions()
    {
        assembly->clear();
        if (conflict) return;
        if (!candidates->currentData().isValid()) {
            for (int i=1;i<std::min(257,candidates->count());++i) {
                const auto address=candidates->itemData(i).toULongLong();
                const auto op=index.code.value(address);
                auto *item=new QTreeWidgetItem(assembly,{hexAddress(address),
                    op.fileOffset ? hexAddress(*op.fileOffset) : "—",
                    op.text.isEmpty() ? "未核实指令" : op.text,QString("候选 %1").arg(i)});
                item->setData(2,Qt::UserRole,i);
                item->setToolTip(2,Qt::convertFromPlainText(op.text));
            }
            return;
        }
        auto pc=candidates->currentData().toULongLong();
        auto first=index.code.constFind(pc);
        if (first==index.code.cend()) {
            notify(index.note.isEmpty() ? "缺少该地址的汇编，不能核对指令边界。" : index.note);
            return;
        }
        if (!candidate()) notify(QString("指令预览  ·  %1  ·  当前不可设点").arg(first->function));
        for (int i=0;i<5 && first!=index.code.cbegin();++i) --first;
        QTreeWidgetItem *highlight=nullptr;
        for (int i=0;i<18 && first!=index.code.cend();++first,++i) {
            auto links=first->lines;
            if (links.isEmpty()) links.append(source::Line{});
            for (const auto &link:links) {
                const auto offset=first->fileOffset;
                const QString label=link.number ? shortPath(link.path)+":"+QString::number(link.number) : "—";
                auto *item=new QTreeWidgetItem(assembly,{hexAddress(first.key()),offset ? hexAddress(*offset) : "—",first->text,label});
                item->setData(0,Qt::UserRole,link.path);
                item->setData(1,Qt::UserRole,link.number);
                item->setToolTip(2,Qt::convertFromPlainText(first->text));
                item->setToolTip(3,Qt::convertFromPlainText(link.path));
                if (first.key()==pc && (!highlight || (link.path==current && link.number==code->textCursor().blockNumber()+1)))
                    highlight=item;
            }
        }
        if (highlight) {
            assembly->setCurrentItem(highlight);
            assembly->scrollToItem(highlight,QAbstractItemView::PositionAtCenter);
        }
    }
    void configure()
    {
        const auto revision=generation;
        QDialog dialog(view);
        dialog.setWindowTitle("源码映射");
        dialog.setObjectName("sourceMappingDialog");
        dialog.resize(590,245);
        auto *form=new QFormLayout(&dialog);
        auto *mode=new QComboBox;
        mode->setObjectName("sourceMode");
        mode->addItems({"本地只读","SSH 远端只读"});
        mode->setCurrentIndex(roots.useRemote ? 1 : 0);
        auto *origin=new QLineEdit(roots.build);
        auto *remote=new QLineEdit(roots.remote);
        auto *local=new QLineEdit(roots.local);
        origin->setObjectName("sourceBuildRoot");
        remote->setObjectName("sourceRemoteRoot");
        local->setObjectName("sourceLocalRoot");
        remote->setPlaceholderText("设备上的绝对目录。本地模式可选填写，用于核对两端内容");
        auto *pick=button("浏览…","sourceBrowse");
        auto *localRow=new QHBoxLayout;
        localRow->addWidget(local,1);
        localRow->addWidget(pick);
        form->addRow("源码来源",mode);
        form->addRow("编译时目录",origin);
        form->addRow("本地目录",localRow);
        form->addRow("SSH 目录",remote);
        auto *note=new QLabel;
        note->setTextFormat(Qt::PlainText);
        note->setWordWrap(true);
        form->addRow(note);
        auto *actions=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        actions->button(QDialogButtonBox::Ok)->setText("应用");
        actions->button(QDialogButtonBox::Cancel)->setText("取消");
        form->addRow(actions);
        auto refresh=[&]{
            const bool ssh=mode->currentIndex()==1;
            local->setEnabled(!ssh);
            pick->setEnabled(!ssh);
            const auto directory=source::normalized(remote->text().trimmed());
            const auto rel=source::relative(current,origin->text().trimmed());
            const auto validRemote=directory.startsWith('/') && directory!="/";
            const auto validLocal=!local->text().isEmpty() && QFileInfo(local->text()).isAbsolute();
            const bool valid=(ssh ? validRemote : validLocal && (remote->text().isEmpty() || validRemote));
            actions->button(QDialogButtonBox::Ok)->setEnabled(valid && !rel.isEmpty());
            if (rel.isEmpty()) note->setText("编译时目录需覆盖当前文件 "+current);
            else if (!valid) note->setText("请选择本地工程或填入设备源码目录。不能授权整个远程根目录。");
            else note->setText("预览  "+(ssh ? directory : local->text())+"/"+rel+"\n映射仅对当前设备与构建生效。");
        };
        QObject::connect(pick,&QPushButton::clicked,&dialog,[&]{
            auto folder=QFileDialog::getExistingDirectory(&dialog,"打开本地工程目录",local->text());
            if (!folder.isEmpty()) local->setText(folder);
        });
        QObject::connect(actions,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        QObject::connect(actions,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        QObject::connect(mode,&QComboBox::currentIndexChanged,&dialog,[=](int option){
            if (option==1 && remote->text().isEmpty() && origin->text().startsWith('/')) remote->setText(origin->text());
            refresh();
        });
        for (auto *field:{origin,local,remote}) QObject::connect(field,&QLineEdit::textChanged,&dialog,refresh);
        refresh();
        if (dialog.exec()!=QDialog::Accepted || revision!=generation) return;
        bindings.clear();
        roots={source::normalized(origin->text().trimmed()),local->text(),source::normalized(remote->text().trimmed()),mode->currentIndex()==1};
        if (!key.isEmpty()) {
            settings.setValue(key+"build",roots.build);
            settings.setValue(key+"local",roots.local);
            settings.setValue(key+"remote",roots.remote);
            settings.setValue(key+"useRemote",roots.useRemote);
        }
        open(current);
    }
    void openIde()
    {
        if (conflict || !external->isEnabled()) return;
        const auto revision=generation;
        QString ide=settings.value("debugSource/idePath").toString();
        if (!QFileInfo(ide).isExecutable()) {
            ide=QFileDialog::getOpenFileName(view,"选择 Visual Studio Code 可执行文件",{},
#ifdef Q_OS_WIN
                "Visual Studio Code (Code.exe)"
#else
                "Visual Studio Code (code)"
#endif
            );
            if (revision!=generation || ide.isEmpty() || !QFileInfo(ide).isExecutable()) return;
            settings.setValue("debugSource/idePath",ide);
        }
        QString file=localFile;
        if (roots.useRemote) {
            if (!temp) temp=std::make_unique<QTemporaryDir>();
            if (!temp->isValid()) { notify("无法创建临时源码目录"); return; }
            const auto name=QCryptographicHash::hash((current+code->toPlainText()).toUtf8(),QCryptographicHash::Sha256).toHex();
            file=temp->filePath(QString::fromLatin1(name.left(24))+".cpp");
            if (!QFile::exists(file)) {
                QFile snapshot(file);
                const auto bytes=code->toPlainText().toUtf8();
                if (!snapshot.open(QIODevice::NewOnly|QIODevice::WriteOnly) ||
                    snapshot.write(bytes)!=bytes.size() || !snapshot.flush() ||
                    !snapshot.setPermissions(QFileDevice::ReadOwner)) {
                    snapshot.remove();
                    notify("不能建立只读副本。请使用内置预览。");
                    return;
                }
            }
        } else if (source::localPath(roots.local,source::relative(current,roots.build))!=file) {
            notify("本地源码路径已变更，请重新加载。"); return;
        }
        const QString location=QDir::toNativeSeparators(file)+":"+QString::number(code->textCursor().blockNumber()+1)+":1";
        const bool ok=QProcess::startDetached(ide,{"--goto",location});
        notify(!ok ? "VS Code 启动失败，请检查可执行文件。" :
            roots.useRemote ? "已在 VS Code 中打开临时只读副本" : "已在 VS Code 中定位本地文件");
    }
};

SourceView::SourceView(QWidget *parent):QWidget(parent),impl_(std::make_unique<Impl>(this)) {}
SourceView::~SourceView() = default;

void SourceView::setTarget(QString exe,QString debug,QString id,SourceFetch fetch,QString deviceId)
{
    impl_->reset();
    if (exe.isEmpty() || !fetch) return;
    impl_->exe=exe;
    impl_->debug=debug.isEmpty() ? exe : debug;
    impl_->buildId=id;
    impl_->fetch=std::move(fetch);
    if (!id.isEmpty() && !deviceId.isEmpty()) {
        const auto digest=QCryptographicHash::hash(deviceId.toUtf8()+'\0'+id.toUtf8(),QCryptographicHash::Sha256);
        impl_->key="debugSource/"+QString::fromLatin1(digest.toHex())+"/";
    }
    impl_->acquire();
}

void SourceView::clearTarget() { impl_->reset(); }

void SourceView::setPoint(std::optional<SourcePoint> point,bool armed)
{
    if (point) setPoints({SourceMark{*point,"A",armed}},"A",armed);
    else setPoints({},QString(),false);
}

void SourceView::setPoints(const QList<SourceMark> &marks,const QString &selected,bool busy)
{
    impl_->marks=marks;
    impl_->selected=selected;
    impl_->armed=busy;
    impl_->discardUnused();
    impl_->refreshPoint();
}

void SourceView::revealPoint(const SourcePoint &p)
{
    auto *row=impl_->leaves.value(p.path);
    if (!row || !impl_->index.files.value(p.path).value(p.line).contains(p.pc)) return;
    if (p.path!=impl_->current || impl_->loading) {
        const QSignalBlocker guard(impl_->tree);
        impl_->tree->setCurrentItem(row);
        impl_->tree->scrollToItem(row);
        impl_->open(p.path,p.line,p.pc);
    } else impl_->jump(p.line,p.pc);
}

bool SourceView::canArm(const SourcePoint &point) const { return impl_->canArm(point); }

} // namespace monitor
