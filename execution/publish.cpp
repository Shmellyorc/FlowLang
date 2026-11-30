#include "execution/publish.h"

#include "document/storage.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace flow::publishing {
namespace {

struct Toolchain {
    QString driver;
    QString triple;
    QString runtime;
    QString gc;
    QStringList arguments;
};

QString readable(std::string_view value)
{
    return QString::fromUtf8(value);
}

QString error(const char* message)
{
    return QCoreApplication::translate("Publish", message);
}

QString configuredClang()
{
    const auto configured = qEnvironmentVariable("FLOWLANG_CLANG");
    if (!configured.isEmpty())
        return configured;
#ifdef Q_OS_WIN
    const auto name = QStringLiteral("clang.exe");
#else
    const auto name = QStringLiteral("clang");
#endif
    const auto bundled = QDir(QCoreApplication::applicationDirPath()).filePath(name);
    if (QFileInfo(bundled).isExecutable())
        return bundled;
    const auto builtWith = QString::fromUtf8(FLOWLANG_CLANG_PATH);
    if (QFileInfo(builtWith).isExecutable())
        return builtWith;
    return QStandardPaths::findExecutable(QStringLiteral("clang-") + QString::fromUtf8(FLOWLANG_LLVM_VERSION).section('.', 0, 0));
}

QString archiveAt(const QDir& kit, const QString& stem)
{
    for (const auto& filename : {stem + ".lib", "lib" + stem + ".a"}) {
        const auto path = kit.filePath(filename);
        if (QFileInfo(path).isFile())
            return path;
    }
    return {};
}

QDir installedKit(const PublishTarget& target)
{
    auto dir = QDir(QCoreApplication::applicationDirPath());
    if (dir.dirName() == "MacOS") {
        const QDir resources(dir.filePath("../Resources/share/flowlang/kits/" + readable(target.id)));
        if (resources.exists())
            return resources;
        dir.cd("../../..");
    } else
        dir.cdUp();
    return QDir(dir.filePath("share/flowlang/kits/" + readable(target.id)));
}

std::expected<Toolchain, QString> toolchainFor(const PublishTarget& target, const QString& kits)
{
    const auto* native = hostPublishTarget();
    const bool host = native && target.id == native->id;
    const auto root = kits.isEmpty() ? qEnvironmentVariable("FLOWLANG_PUBLISH_KITS") : kits;
    auto folder = root.isEmpty() ? installedKit(target) : QDir(QDir(root).filePath(readable(target.id)));
    const auto localKits = QString::fromUtf8(FLOWLANG_PUBLISH_KITS_DIR);
    if (root.isEmpty() && !folder.exists() && !localKits.isEmpty())
        folder = QDir(QDir(localKits).filePath(readable(target.id)));
    Toolchain kit{configuredClang(), readable(target.triple), archiveAt(folder, "flow_runtime"), archiveAt(folder, "gc"), {}};

    QFile recipe(folder.filePath("link.json"));
    if (recipe.exists()) {
        if (!recipe.open(QIODevice::ReadOnly))
            return std::unexpected(recipe.errorString());
        QJsonParseError parse;
        const auto document = QJsonDocument::fromJson(recipe.readAll(), &parse);
        const auto config = document.object();
        if (parse.error != QJsonParseError::NoError || !document.isObject() ||
            (config.contains("args") && !config["args"].isArray()) ||
            (config.contains("driver") && !config["driver"].isString()) ||
            (config.contains("windowsAbi") && !config["windowsAbi"].isString()))
            return std::unexpected(error("Invalid publishing kit configuration at %1.").arg(recipe.fileName()));
        if (const auto driver = config["driver"].toString(); !driver.isEmpty()) {
            kit.driver = QFileInfo(driver).isAbsolute() ? driver :
                driver.contains('/') || driver.contains('\\') ? folder.absoluteFilePath(driver) : QStandardPaths::findExecutable(driver);
        }
        const auto abi = config["windowsAbi"].toString("msvc");
        if (abi != "msvc" && (abi != "gnu" || target.platform != Platform::Windows))
            return std::unexpected(error("The publishing kit has an unsupported Windows ABI."));
        if (abi == "gnu")
            kit.triple = target.architecture == Architecture::X64 ? "x86_64-w64-windows-gnu" : "aarch64-w64-windows-gnu";
        for (const auto& argument : config["args"].toArray()) {
            if (!argument.isString())
                return std::unexpected(error("Publishing kit arguments must be strings."));
            auto value = argument.toString();
            value.replace("@KIT@", folder.absolutePath());
            kit.arguments.push_back(value);
        }
    } else if (!host) {
        return std::unexpected(error("Install the %1 publishing kit with its link.json configuration.").arg(readable(target.label)));
    }
    if (host && root.isEmpty() && !recipe.exists() && (kit.runtime.isEmpty() || kit.gc.isEmpty())) {
        kit.runtime = QString::fromUtf8(FLOWLANG_RUNTIME_ARCHIVE);
        kit.gc = QString::fromUtf8(FLOWLANG_GC_ARCHIVE);
    }
    if (!QFileInfo(kit.runtime).isFile() || !QFileInfo(kit.gc).isFile())
        return std::unexpected(error("The %1 kit is missing its FlowLang runtime or GC archive.").arg(readable(target.label)));
    if (kit.driver.isEmpty() || !QFileInfo(kit.driver).isExecutable())
        return std::unexpected(error("The configured Clang driver was not found. Set FLOWLANG_CLANG or configure the kit's driver."));

    switch (target.platform) {
    case Platform::Linux:
        kit.arguments.append({"-fuse-ld=lld", "-pthread", "-ldl", "-lm"});
        break;
    case Platform::Windows:
        kit.arguments.append("-fuse-ld=lld");
        if (kit.triple.endsWith("-gnu"))
            kit.arguments.append("-static");
        else
            kit.arguments.append("-fms-runtime-lib=dll");
        break;
    case Platform::macOS:
        if (!recipe.exists()) {
            QProcess sdk;
            sdk.start("/usr/bin/xcrun", {"--sdk", "macosx", "--show-sdk-path"});
            if (!sdk.waitForFinished(10000) || sdk.exitCode() != 0)
                return std::unexpected(error("The macOS SDK could not be found. Select the installed Xcode command line tools."));
            const auto path = QString::fromUtf8(sdk.readAllStandardOutput().trimmed());
            if (!QFileInfo(path).isDir())
                return std::unexpected(error("xcrun did not report a valid macOS SDK path."));
            kit.arguments.append({"-isysroot", path});
        }
        break;
    }
    return kit;
}

} // namespace

QString destinationFor(const PublishTarget& target, QString path)
{
    if (target.platform == Platform::Windows && !path.endsWith(".exe", Qt::CaseInsensitive))
        path += ".exe";
    return QFileInfo(path).absoluteFilePath();
}

bool canPublishTo(const QString& destination, const QString& manifest, const QStringList& sourcePaths)
{
    const QFileInfo file(destination);
    const auto existing = file.canonicalFilePath();
    const auto same = [&](const QString& source) {
        const QFileInfo candidate(source);
#ifdef Q_OS_WIN
        constexpr auto casing = Qt::CaseInsensitive;
#else
        constexpr auto casing = Qt::CaseSensitive;
#endif
        return file.absoluteFilePath().compare(candidate.absoluteFilePath(), casing) == 0 ||
            (!existing.isEmpty() && existing.compare(candidate.canonicalFilePath(), casing) == 0);
    };
    return !file.isSymLink() && !file.isDir() && !same(manifest) && std::ranges::none_of(sourcePaths, same);
}

std::expected<StagedPublish, QString> prepare(const Program& program, const PublishTarget& target,
                                              const QString& destination, const QString& kits)
{
    auto tools = toolchainFor(target, kits);
    if (!tools)
        return std::unexpected(tools.error());
    auto object = emitNativeObject(program, tools->triple.toStdString());
    if (!object)
        return std::unexpected(QString::fromStdString(object.error()));

    const QFileInfo file(destination);
    auto staging = std::make_unique<QTemporaryDir>(file.absoluteDir().filePath(".flowlang-XXXXXX"));
    if (!staging->isValid())
        return std::unexpected(staging->errorString());
    const auto objectPath = staging->filePath(target.platform == Platform::Windows ? "program.obj" : "program.o");
    if (const auto written = storage::writeBytes(objectPath, QByteArray::fromStdString(*object)); !written)
        return std::unexpected(written.error());
    const auto executable = staging->filePath(file.fileName());
    // Put system libraries last so both one-pass and rescanning linkers resolve the runtime.
    QStringList args{"--target=" + tools->triple, objectPath, tools->runtime, tools->gc, "-o", executable};
    args.append(tools->arguments);
    return StagedPublish{std::move(staging), destination, executable, tools->driver, std::move(args)};
}

std::expected<void, QString> install(const StagedPublish& staged)
{
    QFile input(staged.executable);
    if (!input.open(QIODevice::ReadOnly))
        return std::unexpected(input.errorString());
    QSaveFile output(staged.destination);
    if (!output.open(QIODevice::WriteOnly) || !output.setPermissions(input.permissions()))
        return std::unexpected(output.errorString());
    while (!input.atEnd()) {
        const auto chunk = input.read(128 * 1024);
        if (input.error() != QFileDevice::NoError)
            return std::unexpected(input.errorString());
        if (output.write(chunk) != chunk.size())
            return std::unexpected(output.errorString());
    }
    if (!output.commit())
        return std::unexpected(output.errorString());
    return {};
}

QString runnerPath()
{
#ifdef Q_OS_WIN
    const auto filename = QStringLiteral("flowlang-runner.exe");
#else
    const auto filename = QStringLiteral("flowlang-runner");
#endif
    auto folder = QDir(QCoreApplication::applicationDirPath());
    const auto nearby = folder.filePath(filename);
    if (QFileInfo(nearby).isExecutable())
        return nearby;
    if (folder.dirName() == "MacOS")
        folder.cd("../../..");
    const auto installed = folder.filePath("bin/" + filename);
    if (QFileInfo(installed).isExecutable())
        return installed;
    return {};
}

} // namespace flow::publishing
