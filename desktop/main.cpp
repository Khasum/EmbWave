#include "window.h"
#include <QApplication>
#include <QTimer>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const bool smokeTest = app.arguments().contains("--smoke-test");
    app.setProperty("testMode", smokeTest);
    monitor::Window window;
    if (smokeTest) {
        window.setAttribute(Qt::WA_DontShowOnScreen);
        QTimer::singleShot(0, &window, [&window] {
            QApplication::exit(window.grab().isNull() ? 1 : 0);
        });
    }
    window.show();
    return app.exec();
}
