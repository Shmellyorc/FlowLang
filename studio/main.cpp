#include "studio/window.h"

#include <QApplication>
#include <QStyleFactory>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QApplication::setOrganizationName("FlowLang");
    QApplication::setApplicationName("FlowLang Studio");
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    flow::studio::Window window;
    window.show();
    return app.exec();
}
