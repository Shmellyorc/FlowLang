#include "studio/window.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QStyleFactory>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QApplication::setOrganizationName("FlowLang");
    QApplication::setApplicationName("FlowLang Studio");
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    QCommandLineParser options;
    options.addHelpOption();
    const QCommandLineOption checkStartup(QStringLiteral("check-startup"),
                                          QStringLiteral("Open the Studio window and exit after initialization."));
    options.addOption(checkStartup);
    options.process(app);
    flow::studio::Window window;
    window.show();
    if (options.isSet(checkStartup)) {
        app.processEvents();
        return EXIT_SUCCESS;
    }
    return app.exec();
}
