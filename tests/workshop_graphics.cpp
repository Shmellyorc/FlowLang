#include "studio/window.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTest>
#include <QTimer>

#include <cstdio>
#include <cstdlib>

namespace {

void require(bool condition, const char* detail)
{
    if (condition)
        return;
    std::fprintf(stderr, "%s\n", detail);
    std::exit(EXIT_FAILURE);
}

void chooseFile(const QString& path)
{
    QTimer::singleShot(0, qApp, [path] {
        auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        require(dialog, "Missing file dialog.");
        const QFileInfo file(path);
        dialog->setDirectory(file.absolutePath());
        dialog->selectFile(file.fileName());
        require(QMetaObject::invokeMethod(dialog, "accept"), "Could not accept the file dialog.");
    });
}

void await(const std::function<bool()>& ready, const QPlainTextEdit& output, const char* detail)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 45000)
        QTest::qWait(25);
    if (!ready())
        qCritical().noquote() << output.toPlainText();
    require(ready(), detail);
}

} // namespace

int main(int argc, char** argv)
{
    require(argc == 5, "Expected project, executable destination, target ID, and renderer.");
    qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& message) {
        std::fprintf(stderr, "%s\n", qPrintable(message));
    });
    qInfo("Starting Workshop graphics check.");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    qInfo("Qt application initialized.");
    app.setOrganizationName("FlowLangGraphicsVerification");
    app.setApplicationName("FlowLang Studio");
    const QFileInfo product(QString::fromUtf8(argv[2]));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, product.absolutePath() + "/../studio-config");

    flow::studio::Window studio;
    studio.show();
    const auto action = [&](const char* name) {
        auto* result = studio.findChild<QAction*>(name);
        require(result, name);
        return result;
    };
    chooseFile(QString::fromUtf8(argv[1]));
    action("openProject")->trigger();
    qInfo("Opened Workshop project.");
    auto* target = studio.findChild<QComboBox*>("targetValue");
    require(target, "Missing target selector.");
    const int targetIndex = target->findData(QString::fromUtf8(argv[3]));
    require(targetIndex >= 0, "Target not present in Studio.");
    target->setCurrentIndex(targetIndex);
    const auto backend = QByteArrayView(argv[4]);
    require(backend == "opengl" || backend == "vulkan" || backend == "direct3d12", "Unknown renderer.");
    const auto renderer = backend == "direct3d12" ? "Direct3D 12" : backend == "vulkan" ? "Vulkan" : "OpenGL";
    require(target->toolTip().contains(QString::fromLatin1(renderer) + " is available"),
        qPrintable(target->toolTip()));

    QTimer::singleShot(0, &studio, [renderer] {
        auto* dialog = QApplication::activeModalWidget();
        auto* combo = dialog ? dialog->findChild<QComboBox*>("projectGameRenderer") : nullptr;
        auto* support = dialog ? dialog->findChild<QLabel*>("projectGameRendererSupport") : nullptr;
        auto* status = dialog ? dialog->findChild<QLabel*>("projectSettingsStatus") : nullptr;
        auto* buttons = dialog ? dialog->findChild<QDialogButtonBox*>() : nullptr;
        require(combo && support && status && buttons, "Missing renderer controls in Project Settings.");
        combo->setCurrentText(QString::fromLatin1(renderer));
        require(support->text().contains("Available"), qPrintable(support->text()));
        buttons->button(QDialogButtonBox::Save)->click();
        require(!dialog->isVisible(), qPrintable("Project Settings stayed open after Save. " + status->text()));
    });
    action("viewProjectFile")->trigger();
    qInfo("Saved Workshop renderer selection.");
    auto* output = studio.findChild<QPlainTextEdit*>("applicationOutput");
    require(output, "Missing Studio output.");
    action("runProject")->trigger();
    await([&] { return output->toPlainText().contains("Presented storage.") && action("runProject")->isEnabled(); },
        *output, "Workshop did not finish presenting both rooms in Studio.");
    const auto transcript = output->toPlainText();
    require(transcript.contains(QStringLiteral("SDL3/%1 ready.").arg(QString::fromLatin1(renderer))) &&
        transcript.contains("Presented workshop.") && transcript.contains("Entered StorageRoom at storage-entry."),
        qPrintable(transcript));
    qInfo().noquote() << transcript;

    chooseFile(product.absoluteFilePath());
    action("publishProject")->trigger();
    await([&] { return QFileInfo::exists(product.absoluteFilePath()) &&
        QFileInfo::exists(product.absoluteFilePath() + ".flowpack") && action("runPublishedBuild")->isEnabled(); },
        *output, "Studio failed to publish Workshop and its asset pack.");
    qInfo().noquote() << renderer << "ran in Studio and published successfully.";
}
