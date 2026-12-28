#include "window.h"
#include "build_info.h"
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QPushButton>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QTimer>
#include <utility>

namespace {
int checkPackage(monitor::Window &window)
{
    // Test the installed executable without network or personal workspaces.
#ifdef Q_OS_WIN
    if (QApplication::platformName() != "windows") return 2;
#endif
    auto *pages = window.findChild<QStackedWidget *>("pages");
    if (!pages || pages->count()!=4) return 3;
    for (int i=0; i<pages->count(); ++i) {
        auto *button = window.findChild<QPushButton *>(QString("nav%1").arg(i));
        if (!button) return 3;
        button->click();
        if (pages->currentIndex()!=i || window.grab().isNull()) return 3;
    }
    const std::pair<const char *, const char *> topics[] = {
        {"helpGuide","使用指南"}, {"helpCompatibility","兼容性与限制"},
        {"helpLicense","MIT License"}, {"helpNotices","EmbWave third-party notices"}};
    for (const auto &[id, marker] : topics) {
        auto *action = window.findChild<QAction *>(id);
        if (!action) return 4;
        action->trigger();
        auto *dialog = window.findChild<QDialog *>("helpDialog");
        auto *text = dialog ? dialog->findChild<QTextBrowser *>("helpText") : nullptr;
        if (!text || !text->toPlainText().contains(QString::fromUtf8(marker))) return 4;
        dialog->close();
    }
    return 0;
}
} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationVersion(monitor::clientVersion);
    const bool verify = app.arguments().contains("--check-package");
    const bool smokeTest = verify || app.arguments().contains("--smoke-test");
    app.setProperty("testMode", smokeTest);
    monitor::Window window;
    if (smokeTest) {
        window.setAttribute(Qt::WA_DontShowOnScreen);
        QTimer::singleShot(0, &window, [&window,verify] {
            QApplication::exit(verify ? checkPackage(window) : int(window.grab().isNull()));
        });
    }
    window.show();
    return app.exec();
}
