#include "execution/publish.h"

#include "document/storage.h"
#include "execution/testing.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>

#include <algorithm>

namespace {

int fail(const QString& message)
{
    QTextStream(stderr) << message << Qt::endl;
    return 1;
}

int runTests(const QString& path, const flow::Project& project, const QString& filter, bool listOnly, int timeout)
{
    using namespace flow;
    const auto sources = storage::loadSources(path, project, storage::readDocument, true);
    if (!sources)
        return fail(sources.error());
    auto tests = testing::discover(*sources);
    std::erase_if(tests, [&](const testing::Case& test) {
        return !test.name.contains(filter, Qt::CaseInsensitive) &&
            !QFileInfo(test.path).fileName().contains(filter, Qt::CaseInsensitive);
    });
    QTextStream output(stdout);
    if (tests.empty())
        return fail(filter.isEmpty() ? "This project has no test cases." : "No tests matched the filter.");
    if (listOnly) {
        for (const auto& test : tests)
            output << QFileInfo(test.path).fileName() << " · " << test.name << Qt::endl;
        return 0;
    }
    const auto runner = publishing::runnerPath();
    if (runner.isEmpty())
        return fail("Could not find flowlang-runner alongside flowlang.");
    const auto encoded = testing::encodeSources(*sources);
    int passed = 0;
    for (const auto& test : tests) {
        QTemporaryDir scratch;
        QProcess child;
        child.setWorkingDirectory(QFileInfo(path).absolutePath());
        QElapsedTimer elapsed;
        elapsed.start();
        if (!scratch.isValid())
            return fail("Could not create a test working folder.");
        child.start(runner, {"--test"});
        if (!child.waitForStarted())
            return fail(child.errorString());
        const QJsonObject request{{"sources", encoded}, {"test", testing::selector(test)}, {"testScratch", scratch.path()}};
        child.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
        child.closeWriteChannel();
        const bool finished = child.waitForFinished(timeout);
        if (!finished && child.state() != QProcess::NotRunning) {
            child.kill();
            child.waitForFinished();
        }
        const bool success = finished && child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0;
        passed += success;
        output << (success ? "PASS  " : "FAIL  ") << test.name << " (" << QFileInfo(test.path).fileName()
               << ", " << elapsed.elapsed() << " ms)" << Qt::endl;
        const auto log = QString::fromUtf8(child.readAllStandardOutput()).trimmed();
        if (!log.isEmpty())
            output << log << Qt::endl;
        if (!finished)
            output << "  Timed out after " << timeout << " ms." << Qt::endl;
        for (const auto& line : child.readAllStandardError().split('\n')) {
            if (line.trimmed().isEmpty())
                continue;
            const bool assertion = line.startsWith("@flowtest ");
            const auto error = QJsonDocument::fromJson(assertion ? line.sliced(10) : line).object();
            if (error.isEmpty()) {
                output << line << Qt::endl;
                continue;
            }
            output << "  " << error["message"].toString();
            if (!error["block"].toString().isEmpty())
                output << " [block " << error["block"].toString() << ']';
            output << Qt::endl;
            if (assertion)
                output << "  Expected " << error["expected"].toString() << ", got " << error["actual"].toString() << Qt::endl;
        }
    }
    const auto failed = qsizetype(tests.size()) - passed;
    output << passed << " passed, " << failed << " failed." << Qt::endl;
    return failed == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("flowlang");
    QCommandLineParser parser;
    parser.setApplicationDescription("Test or publish a FlowLang project.");
    parser.addHelpOption();
    parser.addPositionalArgument("command", "test, publish, or targets");
    parser.addPositionalArgument("project", "Path to a .project file.", "[project]");
    const QCommandLineOption targetOption(QStringList{"t", "target"}, "Target from flowlang targets.", "id");
    const QCommandLineOption outputOption(QStringList{"o", "output"}, "Executable destination.", "path");
    const QCommandLineOption profileOption("profile", "Use the publish settings from a project build profile.", "name");
    const QCommandLineOption kitsOption("kits", "Directory containing per-target publishing kits.", "directory");
    const QCommandLineOption filterOption("filter", "Run tests matching a case or sheet name.", "text");
    const QCommandLineOption listOption("list", "List matching tests without executing them.");
    const QCommandLineOption timeoutOption("timeout", "Per-test timeout in milliseconds.", "ms", QString::number(flow::testing::timeoutMs));
    parser.addOptions({targetOption, outputOption, profileOption, kitsOption, filterOption, listOption, timeoutOption});
    parser.process(app);
    const auto positionals = parser.positionalArguments();
    if (positionals == QStringList{"targets"}) {
        QTextStream out(stdout);
        for (const auto& target : flow::publishTargets())
            out << QString::fromUtf8(target.id) << '\t' << QString::fromUtf8(target.label)
                << (flow::hostPublishTarget() == &target ? " (host)" : "") << '\n';
        return 0;
    }
    const bool test = !positionals.isEmpty() && positionals.front() == "test";
    if (positionals.size() != 2 || (!test && (positionals.front() != "publish" || !parser.isSet(outputOption))))
        parser.showHelp(2);

    using namespace flow;
    const QFileInfo manifest(positionals.back());
    const auto project = storage::readProject(manifest.absoluteFilePath());
    if (!project)
        return fail(project.error());
    if (test) {
        bool ok = false;
        const int timeout = parser.value(timeoutOption).toInt(&ok);
        if (!ok || timeout <= 0)
            return fail("Provide a positive timeout in milliseconds.");
        return runTests(manifest.absoluteFilePath(), *project, parser.value(filterOption), parser.isSet(listOption), timeout);
    }
    const Project::BuildProfile* profile = nullptr;
    if (parser.isSet(profileOption)) {
        const auto found = std::ranges::find(project->buildProfiles, parser.value(profileOption).toStdString(),
            &Project::BuildProfile::name);
        if (found == project->buildProfiles.end())
            return fail("Unknown build profile.");
        profile = &*found;
    }
    const auto* target = parser.isSet(targetOption) ? findPublishTarget(parser.value(targetOption).toStdString()) :
        profile ? findPublishTarget(profile->targets.front()) : hostPublishTarget();
    if (!target)
        return fail("Unknown publishing target. Use flowlang targets.");
    const auto sources = storage::loadSources(manifest.absoluteFilePath(), *project);
    if (!sources)
        return fail(sources.error());
    if (profile && std::ranges::find(profile->targets, target->id) == profile->targets.end())
        return fail("Select a target included in the build profile.");
    const bool bundle = publishing::isMacBundle(*target, profile);
    const auto output = publishing::destinationFor(*target, parser.value(outputOption), bundle);
    if (!publishing::canPublishTo(output, manifest.absoluteFilePath(), sources->paths + sources->assets + sources->testPaths, bundle))
        return fail("Choose a destination outside the project's source files and assets.");
    const auto program = analyze(sources->documents);
    if (!program)
        return fail(QString::fromStdString(program.error().code + " " + program.error().message));
    auto staged = publishing::prepare(*program, *target, output, parser.value(kitsOption), &*project, profile);
    if (!staged)
        return fail(staged.error());
    if (auto assets = publishing::planAssets(*staged, *project, manifest.absoluteFilePath()); !assets)
        return fail(assets.error());
    auto commands = staged->nextLinks;
    commands.prepend({staged->driver, staged->arguments});
    for (const auto& command : commands) {
        QProcess linker;
        linker.setProcessChannelMode(QProcess::ForwardedChannels);
        linker.start(command.driver, command.arguments);
        if (!linker.waitForStarted() || !linker.waitForFinished(-1) ||
            linker.exitStatus() != QProcess::NormalExit || linker.exitCode())
            return fail(QStringLiteral("Linking failed. %1").arg(linker.errorString()));
    }
    if (const auto installed = publishing::install(*staged); !installed)
        return fail(installed.error());
    QTextStream(stdout) << output << Qt::endl;
    return 0;
}
