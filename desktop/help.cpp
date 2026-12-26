#include "help.h"
#include "build_info.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <libssh2.h>

namespace monitor {
namespace {
struct Topic {
    const char *title;
    const char *action;
    const char *path;
};
constexpr Topic guide{"使用指南", "helpGuide", "docs/user-guide.md"};
constexpr Topic compatibility{"兼容性与限制", "helpCompatibility", "docs/compatibility.md"};
constexpr Topic license{"项目许可证", "helpLicense", "LICENSE"};
constexpr Topic notices{"第三方组件", "helpNotices", "THIRD-PARTY.md"};

void openFolder(QWidget *parent, const QString &directory) {
    if (!QDir().mkpath(directory) || !QDesktopServices::openUrl(QUrl::fromLocalFile(directory)))
        QMessageBox::warning(parent,"无法打开目录",QDir::toNativeSeparators(directory));
}

// Handle local document links ourselves. Never execute license files.
void showTopic(QMainWindow *window, Topic topic) {
    auto *dialog = window->findChild<QDialog *>("helpDialog");
    if (!dialog) {
        dialog = new QDialog(window);
        if (window->testAttribute(Qt::WA_DontShowOnScreen))
            dialog->setAttribute(Qt::WA_DontShowOnScreen);
        dialog->setObjectName("helpDialog");
        dialog->resize(790, 600);
        auto *box = new QVBoxLayout(dialog);
        auto *bar = new QHBoxLayout;
        auto *search = new QLineEdit;
        search->setObjectName("helpSearch");
        search->setPlaceholderText("在本页查找    Ctrl+F");
        search->setClearButtonEnabled(true);
        auto *next = new QPushButton("下一处");
        auto *folder = new QPushButton("打开许可目录");
        folder->setObjectName("noticesDirectory");
        bar->addWidget(search, 1);
        bar->addWidget(next);
        bar->addWidget(folder);
        box->addLayout(bar);
        auto *text = new QTextBrowser;
        text->setObjectName("helpText");
        text->setOpenLinks(false);
        text->document()->setDocumentMargin(16);
        box->addWidget(text);
        auto *find = new QShortcut(QKeySequence::Find,dialog);
        QObject::connect(find,&QShortcut::activated,search,[search] {
            search->setFocus();
            search->selectAll();
        });
        QObject::connect(next,&QPushButton::clicked,dialog,[text,search] {
            if (search->text().isEmpty() || text->find(search->text())) return;
            text->moveCursor(QTextCursor::Start);
            if (!text->find(search->text())) QApplication::beep();
        });
        QObject::connect(search,&QLineEdit::returnPressed,next,&QPushButton::click);
        next->setAutoDefault(false);
        folder->setAutoDefault(false);
        QObject::connect(folder,&QPushButton::clicked,dialog,[dialog] {
            openFolder(dialog,QCoreApplication::applicationDirPath()+"/licenses");
        });
        QObject::connect(text,&QTextBrowser::anchorClicked,dialog,[window,dialog](const QUrl &url) {
            if (url == QUrl("user-guide.md")) showTopic(window,guide);
            if (url == QUrl("compatibility.md")) showTopic(window,compatibility);
            if (url.scheme() == "https") QDesktopServices::openUrl(url);
            if (url.isRelative() && url.path().startsWith("licenses/")) {
                const QDir root(QCoreApplication::applicationDirPath());
                const auto licenses = QDir(root.filePath("licenses")).canonicalPath();
                const QFileInfo item(root.filePath(url.path()));
                if (licenses.isEmpty() || !item.canonicalFilePath().startsWith(licenses + '/')) return;
                openFolder(dialog,item.isDir() ? item.canonicalFilePath() : item.canonicalPath());
            }
        });
    }
    dialog->setWindowTitle(QString("EmbWave · %1").arg(topic.title));
    dialog->findChild<QLineEdit *>("helpSearch")->clear();
    auto *text = dialog->findChild<QTextBrowser *>("helpText");
    const auto dir = QCoreApplication::applicationDirPath();
    QFile file(dir + "/" + topic.path);
    const bool available = file.open(QIODevice::ReadOnly);
    dialog->findChild<QPushButton *>("noticesDirectory")->setVisible(
        available && QString::fromLatin1(topic.action) == notices.action && QDir(dir + "/licenses").exists());
    if (!available)
        text->setPlainText(QString("未找到 %1。请解压完整便携包后重试。\n第三方清单在生成便携包时创建。").arg(topic.path));
    else if (file.fileName().endsWith(".md"))
        text->document()->setMarkdown(QString::fromUtf8(file.readAll()),
            QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) | QTextDocument::MarkdownNoHTML);
    else
        text->setPlainText(QString::fromUtf8(file.readAll()));
    text->moveCursor(QTextCursor::Start);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}
} // namespace

void addHelpMenu(QMainWindow *window, const QString &settingsDirectory) {
    auto *menu=window->menuBar()->addMenu("帮助");
    for (const auto &topic : {guide, compatibility, license, notices}) {
        auto *action = menu->addAction(topic.title,window,[window,topic] { showTopic(window,topic); });
        action->setObjectName(topic.action);
        if (action->objectName() == guide.action) action->setShortcut(QKeySequence::HelpContents);
    }
    menu->addSeparator();
    menu->addAction("打开配置目录",window,[window,settingsDirectory] {
        openFolder(window,settingsDirectory);
    });
    menu->addAction("关于 EmbWave",window,[window] {
        QMessageBox about(QMessageBox::NoIcon,"关于 EmbWave",releaseName,QMessageBox::Ok,window);
        about.setIconPixmap(window->windowIcon().pixmap(56,56));
        about.setInformativeText(QString("嵌入式 Linux 设备监控与只读变量波形\n\nQt %1    ·    libssh2 %2\n"
            "Linux x86_64 / ARM64    ·    快照协议 v1\n\n© 2026 Khasum    ·    MIT License\n"
            "第三方组件的许可条款见帮助菜单。").arg(qVersion(), libssh2_version(0)));
        about.exec();
    })->setObjectName("helpAbout");
}
} // namespace monitor
