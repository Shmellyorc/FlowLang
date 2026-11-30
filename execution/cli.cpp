#include "execution/publish.h"

#include "document/storage.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTextStream>

namespace {

int fail(const QString& message)
{
    QTextStream(stderr) << message << Qt::endl;
    return 1;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("flowlang");
    QCommandLineParser parser;
    parser.setApplicationDescription("Publish a FlowLang project as a native executable.");
    parser.addHelpOption();
    parser.addPositionalArgument("command", "publish or targets");
    parser.addPositionalArgument("project", "Path to the .project file for publish.", "[project]");
    const QCommandLineOption targetOption(QStringList{"t", "target"}, "Target from flowlang targets.", "id");
    const QCommandLineOption outputOption(QStringList{"o", "output"}, "Executable destination.", "path");
    const QCommandLineOption kitsOption("kits", "Directory containing per-target publishing kits.", "directory");
    parser.addOptions({targetOption, outputOption, kitsOption});
    parser.process(app);
    const auto positionals = parser.positionalArguments();
    if (positionals == QStringList{"targets"}) {
        QTextStream out(stdout);
        for (const auto& target : flow::publishTargets())
            out << QString::fromUtf8(target.id) << '\t' << QString::fromUtf8(target.label)
                << (flow::hostPublishTarget() == &target ? " (host)" : "") << '\n';
        return 0;
    }
    if (positionals.size() != 2 || positionals.front() != "publish" || !parser.isSet(outputOption))
        parser.showHelp(2);

    using namespace flow;
    const auto* target = parser.isSet(targetOption) ? findPublishTarget(parser.value(targetOption).toStdString()) :
        hostPublishTarget();
    if (!target)
        return fail("Unknown publishing target. Use flowlang targets.");
    const QFileInfo manifest(positionals.back());
    const auto project = storage::readProject(manifest.absoluteFilePath());
    if (!project)
        return fail(project.error());
    const auto output = publishing::destinationFor(*target, parser.value(outputOption));
    if (!publishing::canPublishTo(output, manifest.absoluteFilePath(), *project))
        return fail("Choose a destination outside the project's source files.");
    std::vector<Document> documents;
    for (const auto& sheet : project->sheets) {
        const auto path = manifest.absoluteDir().filePath(QString::fromStdString(sheet));
        if (QFileInfo(path).isSymLink())
            return fail(QStringLiteral("Source sheet links are unsupported. %1").arg(path));
        auto document = storage::readDocument(path);
        if (!document)
            return fail(QStringLiteral("%1: %2").arg(path, document.error()));
        documents.push_back(std::move(*document));
    }
    const auto program = analyze(documents);
    if (!program)
        return fail(QString::fromStdString(program.error().code + " " + program.error().message));
    auto staged = publishing::prepare(*program, *target, output, parser.value(kitsOption));
    if (!staged)
        return fail(staged.error());
    QProcess linker;
    linker.setProcessChannelMode(QProcess::ForwardedChannels);
    linker.start(staged->driver, staged->arguments);
    if (!linker.waitForStarted() || !linker.waitForFinished(-1) || linker.exitStatus() != QProcess::NormalExit || linker.exitCode())
        return fail(QStringLiteral("Linking failed. %1").arg(linker.errorString()));
    if (const auto installed = publishing::install(*staged); !installed)
        return fail(installed.error());
    QTextStream(stdout) << output << Qt::endl;
    return 0;
}
