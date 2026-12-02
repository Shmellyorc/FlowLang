#include "execution/publish.h"

#include "document/storage.h"
#include "runtime/assetpack.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QVersionNumber>
#include <QXmlStreamWriter>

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

QDir kitDirectory(const PublishTarget& target, const QString& root)
{
    auto folder = root.isEmpty() ? installedKit(target) : QDir(QDir(root).filePath(readable(target.id)));
    const auto localKits = QString::fromUtf8(FLOWLANG_PUBLISH_KITS_DIR);
    if (root.isEmpty() && !folder.exists() && !localKits.isEmpty())
        return QDir(QDir(localKits).filePath(readable(target.id)));
    return folder;
}

bool useBuildTreeKit(const PublishTarget& target, const QString& root, const QDir& folder)
{
    const auto* native = hostPublishTarget();
    return native && native->id == target.id && root.isEmpty() && !folder.exists("link.json");
}

struct GameKit {
    QString game;
    QString sdl;
    QString moltenVkLibrary;
    QString moltenVkLicense;
    bool vulkan = false;
    bool direct3d12 = false;

    bool available() const { return QFileInfo(game).isFile() && QFileInfo(sdl).isFile(); }
};

GameKit gameKitFor(const PublishTarget& target, const QString& root, const QDir& folder)
{
    GameKit kit{archiveAt(folder, "flow_game"), archiveAt(folder, "flow_sdl3"),
        folder.filePath("libMoltenVK.dylib"), folder.filePath("MoltenVK.LICENSE")};
    auto renderers = folder.filePath("game-renderers.txt");
#ifdef FLOWLANG_GAME_ARCHIVE
    if (!kit.available() && useBuildTreeKit(target, root, folder)) {
        kit.game = QString::fromUtf8(FLOWLANG_GAME_ARCHIVE);
        kit.sdl = QString::fromUtf8(FLOWLANG_SDL_ARCHIVE);
        renderers = QString::fromUtf8(FLOWLANG_GAME_RENDERERS);
#ifdef FLOWLANG_MOLTENVK_LIBRARY
        kit.moltenVkLibrary = QString::fromUtf8(FLOWLANG_MOLTENVK_LIBRARY);
        kit.moltenVkLicense = QString::fromUtf8(FLOWLANG_MOLTENVK_LICENSE);
#endif
    }
#endif
    QFile metadata(renderers);
    if (metadata.open(QIODevice::ReadOnly)) {
        const auto supported = metadata.readAll().simplified().split(' ');
        kit.vulkan = supported.contains("vulkan");
        kit.direct3d12 = supported.contains("direct3d12");
    }
    return kit;
}

QString rendererIssue(const GameKit& kit, const PublishTarget& target, GameRenderer renderer, bool bundle)
{
    if (renderer == GameRenderer::Direct3D12 && target.platform != Platform::Windows)
        return error("Direct3D 12 requires a Windows publishing target.");
    if (!kit.available())
        return error("The %1 kit does not include the SDL3 game runtime.").arg(readable(target.label));
    if (renderer == GameRenderer::OpenGL)
        return {};
    if (renderer == GameRenderer::Direct3D12)
        return kit.direct3d12 ? QString{} : error("The %1 kit needs Direct3D 12 support built with DXC.").arg(readable(target.label));
    if (!kit.vulkan)
        return error("The %1 kit does not advertise Vulkan support. Install a kit built with Vulkan headers and glslc.")
            .arg(readable(target.label));
    if (bundle && (!QFileInfo(kit.moltenVkLibrary).isFile() || !QFileInfo(kit.moltenVkLicense).isFile()))
        return error("The %1 kit is missing the MoltenVK library or license required for a Vulkan app bundle.")
            .arg(readable(target.label));
    return {};
}

std::expected<Toolchain, QString> toolchainFor(const PublishTarget& target, const QString& root, const QDir& folder)
{
    const auto* native = hostPublishTarget();
    const bool host = native && target.id == native->id;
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

bool isMacBundle(const PublishTarget& target, const Project::BuildProfile* profile)
{
    return target.platform == Platform::macOS && profile && profile->macBundle.enabled;
}

QString rendererIssue(const PublishTarget& target, GameRenderer renderer, bool macBundle, const QString& kits)
{
    const auto root = kits.isEmpty() ? qEnvironmentVariable("FLOWLANG_PUBLISH_KITS") : kits;
    const auto folder = kitDirectory(target, root);
    const auto issue = rendererIssue(gameKitFor(target, root, folder), target, renderer, macBundle);
    const auto* host = hostPublishTarget();
    if (issue.isEmpty() && (!host || host->id != target.id) && !folder.exists("link.json"))
        return error("The %1 cross-publishing kit is missing link.json.").arg(readable(target.label));
    return issue;
}

QString destinationFor(const PublishTarget& target, QString path, bool macBundle)
{
    if (macBundle && !path.endsWith(".app", Qt::CaseInsensitive))
        path += ".app";
    if (target.platform == Platform::Windows && !path.endsWith(".exe", Qt::CaseInsensitive))
        path += ".exe";
    return QFileInfo(path).absoluteFilePath();
}

bool canPublishTo(const QString& destination, const QString& manifest, const QStringList& sourcePaths, bool bundle)
{
    const QFileInfo file(destination);
    const auto existing = file.canonicalFilePath();
#ifdef Q_OS_WIN
    constexpr auto casing = Qt::CaseInsensitive;
#else
    constexpr auto casing = Qt::CaseSensitive;
#endif
    const auto same = [&](const QString& source) {
        const QFileInfo candidate(source);
        return file.absoluteFilePath().compare(candidate.absoluteFilePath(), casing) == 0 ||
            (!existing.isEmpty() && existing.compare(candidate.canonicalFilePath(), casing) == 0);
    };
    const auto insideBundle = [&](const QString& source) {
        if (!bundle || source.isEmpty())
            return false;
        const auto prefix = QDir::cleanPath(file.absoluteFilePath()) + '/';
        const auto candidate = QFileInfo(source);
        return candidate.absoluteFilePath().startsWith(prefix, casing) ||
            (!existing.isEmpty() && candidate.canonicalFilePath().startsWith(existing + '/', casing));
    };
    return !file.isSymLink() && (bundle ? !file.exists() || file.isDir() : !file.isDir()) &&
        !same(manifest) && !insideBundle(manifest) && std::ranges::none_of(sourcePaths, [&](const auto& source) {
            return same(source) || insideBundle(source);
        });
}

static std::expected<StagedPublish, QString> prepareSlice(const Program& program, const PublishTarget& target,
    const QString& destination, const QString& kits, const Project::BuildProfile* profile,
    const QString& packName, const QByteArray& packKey, const GameWindowSettings* window)
{
    QStringList archives;
    QStringList nativeLinkArguments;
    for (const auto& dependency : program.nativeModules) {
        const auto artifact = std::ranges::find(dependency.binding.artifacts, target.id, &NativeArtifact::target);
        const auto name = readable(dependency.name + " " + dependency.binding.libraryVersion);
        if (artifact == dependency.binding.artifacts.end() || artifact->archives.empty())
            return std::unexpected(error("%1 has no publish archives for %2.").arg(name, readable(target.label)));
        QStringList artifacts{readable(artifact->library)};
        for (const auto& archive : artifact->archives) {
            const auto path = readable(archive);
            if (!QFileInfo(path).isFile())
                return std::unexpected(error("%1 needs the %2 archive at %3.").arg(name, readable(target.label), path));
            archives.append(path);
            artifacts.append(path);
        }
        if (!canPublishTo(destination, {}, artifacts, isMacBundle(target, profile)))
            return std::unexpected(error("Choose a destination outside the native library's files."));
        for (const auto& argument : artifact->linkArguments)
            nativeLinkArguments.append(readable(argument));
    }
    const auto kitRoot = kits.isEmpty() ? qEnvironmentVariable("FLOWLANG_PUBLISH_KITS") : kits;
    const auto kitFolder = kitDirectory(target, kitRoot);
    auto tools = toolchainFor(target, kitRoot, kitFolder);
    if (!tools)
        return std::unexpected(tools.error());
    const QFileInfo file(destination);
    const bool bundle = isMacBundle(target, profile);
    const auto game = gameKitFor(target, kitRoot, kitFolder);
    const auto renderer = window ? window->renderer : GameRenderer::OpenGL;
    const bool bundleVulkan = program.usesGameRuntime && bundle &&
        (renderer == GameRenderer::Vulkan || (renderer == GameRenderer::OpenGL && program.selectsGameRenderer && game.vulkan));
    if (program.usesGameRuntime) {
        const auto required = bundleVulkan ? GameRenderer::Vulkan : renderer;
        if (const auto issue = rendererIssue(game, target, required, bundle); !issue.isEmpty())
            return std::unexpected(issue);
    }
    QString runtimePack = packName;
    if (bundle && !packName.isEmpty())
        runtimePack.prepend("../Resources/");
    if (bundle) {
        const auto minimum = readable(profile->macBundle.minimumVersion);
        qsizetype suffix = 0;
        const auto version = QVersionNumber::fromString(minimum, &suffix);
        if (minimum.size() != suffix || version.segmentCount() > 3 || version < QVersionNumber(14, 4))
            return std::unexpected(error("The bundle needs a valid macOS minimum version of at least 14.4."));
        tools->triple.replace("macosx14.4", "macosx" + minimum);
        tools->arguments.append("-mmacosx-version-min=" + minimum);
    }
    auto object = emitNativeObject(program, tools->triple.toStdString(), runtimePack.toStdString(),
        std::string_view(packKey.constData(), packKey.size()), window);
    if (!object)
        return std::unexpected(QString::fromStdString(object.error()));

    auto staging = std::make_unique<QTemporaryDir>(file.absoluteDir().filePath(".flowlang-XXXXXX"));
    if (!staging->isValid())
        return std::unexpected(staging->errorString());
    const auto objectPath = staging->filePath(target.platform == Platform::Windows ? "program.obj" : "program.o");
    if (const auto written = storage::writeBytes(objectPath, QByteArray::fromStdString(*object)); !written)
        return std::unexpected(written.error());
    const auto executable = staging->filePath(bundle ? file.completeBaseName() : file.fileName());
    // Put system libraries last so both one-pass and rescanning linkers resolve the runtime.
    QStringList args{"--target=" + tools->triple, objectPath};
    if (program.usesGameRuntime)
        args.append(game.game);
    args.append({tools->runtime, tools->gc, "-o", executable});
    args.append(archives);
    args.append(nativeLinkArguments);
    if (program.usesGameRuntime) {
        args.append(game.sdl);
        if (target.platform == Platform::macOS) {
            args.append({"-lc++", "-lobjc"});
            for (const auto* framework : {"Cocoa", "CoreFoundation", "IOKit", "ForceFeedback", "CoreVideo",
                     "CoreAudio", "AudioToolbox", "AVFoundation", "Carbon", "CoreGraphics", "CoreMotion",
                     "CoreBluetooth", "CoreMedia", "Foundation", "GameController", "Metal", "QuartzCore",
                     "UniformTypeIdentifiers", "CoreHaptics"})
                args.append({"-framework", QString::fromLatin1(framework)});
        } else if (target.platform == Platform::Windows) {
            const bool mingw = tools->triple.endsWith("-gnu");
            if (mingw)
                args.append("-lc++");
            for (const auto* library : {"kernel32", "user32", "gdi32", "winmm", "imm32", "ole32",
                     "oleaut32", "version", "uuid", "advapi32", "setupapi", "shell32", "dinput8"}) {
                if (mingw)
                    args.append("-l" + QString::fromLatin1(library));
                else
                    args.append({"-Xlinker", "/DEFAULTLIB:" + QString::fromLatin1(library) + ".lib"});
            }
            if (game.direct3d12) {
                if (mingw)
                    args.append({"-ld3d12", "-ldxgi"});
                else
                    args.append({"-Xlinker", "/DEFAULTLIB:d3d12.lib", "-Xlinker", "/DEFAULTLIB:dxgi.lib"});
            }
        } else {
            args.append("-lstdc++");
        }
    }
    args.append(tools->arguments);
    StagedPublish staged{std::move(staging), destination, executable, tools->driver, std::move(args),
        packName, packKey, profile ? profile->packChunkKiB : 256};
    if (bundleVulkan) {
        staged.moltenVkLibrary = game.moltenVkLibrary;
        staged.moltenVkLicense = game.moltenVkLicense;
    }
    return staged;
}

std::expected<StagedPublish, QString> prepare(const Program& program, const PublishTarget& target,
    const QString& destination, const QString& kits, const Project* project, const Project::BuildProfile* profile)
{
    const QFileInfo file(destination);
    const bool bundle = isMacBundle(target, profile);
    const auto name = bundle ? file.completeBaseName() : file.fileName();
    if (name.isEmpty() || name == "." || name == "..")
        return std::unexpected(error("Choose a valid executable name."));
    const auto packName = project && project->bundleAssets && !project->assets.empty()
        ? name + QStringLiteral(".flowpack") : QString{};
    const auto packKey = !packName.isEmpty() && profile && profile->encryptPack
        ? randomPackBytes(FLOW_PACK_KEY_SIZE) : QByteArray{};
    auto window = project ? project->gameWindow : std::nullopt;
    if (window && window->title.empty())
        window->title = project->name;
    auto primary = prepareSlice(program, target, destination, kits, profile, packName, packKey, window ? &*window : nullptr);
    if (!primary)
        return primary;
    primary->targetId = readable(target.id);
    if (const auto* host = hostPublishTarget())
        primary->runnableOnHost = host->id == target.id ||
            (bundle && profile->macBundle.universal && host->platform == target.platform);
    if (bundle && profile->macBundle.universal)
        primary->targetId = QStringLiteral("macos-universal");
    if (!bundle)
        return primary;
    primary->bundleRoot = primary->directory->filePath("product.app");
    const QDir root(primary->bundleRoot);
    if (!QDir().mkpath(root.filePath("Contents/MacOS")) || !QDir().mkpath(root.filePath("Contents/Resources")))
        return std::unexpected(error("Could not create the staged macOS bundle."));
    const auto& mac = profile->macBundle;
    const auto plistPath = root.filePath("Contents/Info.plist");
    QSaveFile plist(plistPath);
    if (!plist.open(QIODevice::WriteOnly))
        return std::unexpected(plist.errorString());
    QXmlStreamWriter xml(&plist);
    xml.setAutoFormatting(true);
    xml.writeStartDocument();
    xml.writeDTD(QStringLiteral("<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">"));
    xml.writeStartElement("plist");
    xml.writeAttribute("version", "1.0");
    xml.writeStartElement("dict");
    const auto value = [&](QAnyStringView key, QAnyStringView data) {
        xml.writeTextElement("key", key);
        xml.writeTextElement("string", data);
    };
    value("CFBundleExecutable", name);
    value("CFBundlePackageType", "APPL");
    value("CFBundleName", project ? readable(project->name) : name);
    value("CFBundleDisplayName", mac.displayName.empty() ? (project ? readable(project->name) : name) : readable(mac.displayName));
    auto identifier = readable(mac.identifier);
    if (identifier.isEmpty()) {
        QString component;
        for (const QChar ch : name) {
            const auto ascii = ch.unicode();
            component += (ascii >= 'a' && ascii <= 'z') || (ascii >= 'A' && ascii <= 'Z') ||
                (ascii >= '0' && ascii <= '9') ? ch.toLower() : QChar('-');
        }
        identifier = "org.flowlang.app-" + component;
    }
    value("CFBundleIdentifier", identifier);
    value("CFBundleShortVersionString", readable(mac.version));
    value("CFBundleVersion", readable(mac.version));
    value("LSMinimumSystemVersion", readable(mac.minimumVersion));
    if (!mac.icon.empty()) {
        primary->iconSource = readable(mac.icon);
        value("CFBundleIconFile", "Application.icns");
    }
    xml.writeEndElement();
    xml.writeEndElement();
    xml.writeEndDocument();
    if (xml.hasError() || !plist.commit())
        return std::unexpected(plist.errorString());
    const auto bundleExecutable = root.filePath("Contents/MacOS/" + name);
    if (!mac.universal)
        return primary;

    const auto* other = findPublishTarget(target.architecture == Architecture::X64 ? "macos-arm64" : "macos-x64");
    auto secondary = prepareSlice(program, *other, destination, kits, profile, packName, packKey, window ? &*window : nullptr);
    if (!secondary)
        return std::unexpected(secondary.error());
    auto lipo = QStandardPaths::findExecutable("llvm-lipo", {QFileInfo(primary->driver).absolutePath()});
    if (lipo.isEmpty())
        lipo = QStandardPaths::findExecutable("llvm-lipo");
    if (lipo.isEmpty())
        lipo = QStandardPaths::findExecutable("lipo");
    if (lipo.isEmpty())
        return std::unexpected(error("Universal publishing requires llvm-lipo or Apple's lipo tool."));
    if (primary->moltenVkLibrary.isEmpty()) {
        primary->moltenVkLibrary = secondary->moltenVkLibrary;
        primary->moltenVkLicense = secondary->moltenVkLicense;
    }
    if (!primary->moltenVkLibrary.isEmpty()) {
        QProcess architectures;
        architectures.start(lipo, {primary->moltenVkLibrary, "-archs"});
        if (!architectures.waitForFinished(5000) || architectures.exitCode() != 0)
            return std::unexpected(error("Could not read the MoltenVK library's architectures."));
        const auto slices = architectures.readAllStandardOutput().simplified().split(' ');
        if (!slices.contains("x86_64") || !slices.contains("arm64"))
            return std::unexpected(error("Universal Vulkan publishing requires the universal MoltenVK library."));
    }
    primary->nextLinks.push_back({secondary->driver, secondary->arguments});
    primary->nextLinks.push_back({lipo, {"-create", primary->executable, secondary->executable, "-output", bundleExecutable}});
    primary->executable = bundleExecutable;
    primary->secondaryDirectory = std::move(secondary->directory);
    return primary;
}

namespace {

std::expected<void, QString> copyFile(const QString& source, const QString& destination)
{
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
        return std::unexpected(input.errorString());
    QSaveFile output(destination);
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

} // namespace

std::expected<void, QString> planAssets(StagedPublish& staged, const Project& project, const QString& manifest)
{
    const auto root = QFileInfo(manifest).absoluteDir();
    if (!staged.iconSource.isEmpty()) {
        const QFileInfo icon(root.filePath(staged.iconSource));
        if (!icon.isFile() || !icon.canonicalFilePath().startsWith(root.canonicalPath() + '/'))
            return std::unexpected(error("Could not open the project’s macOS .icns icon."));
        const auto path = QDir(staged.bundleRoot).filePath("Contents/Resources/Application.icns");
        if (auto copied = copyFile(icon.absoluteFilePath(), path); !copied)
            return copied;
    }
    if (staged.packName.isEmpty())
        return {};
    const auto destination = QFileInfo(staged.destination).absoluteDir().filePath(staged.packName);
    if (QFileInfo(destination).isSymLink() || !canPublishTo(destination, manifest, {}))
        return std::unexpected(error("Choose a destination outside the project's files."));
    for (const auto& asset : project.assets)
        if (!canPublishTo(destination, manifest, {root.filePath(readable(asset))}))
            return std::unexpected(error("Choose a pack name distinct from the project's assets."));
    auto report = writeAssetPack(staged.directory->filePath(staged.packName), root.absolutePath(),
        project.assets, staged.packChunkKiB * 1024, staged.packKey);
    if (!report)
        return std::unexpected(report.error());
    staged.packReport = *report;
    return {};
}

QString publishedExecutable(const StagedPublish& staged)
{
    if (staged.bundleRoot.isEmpty())
        return staged.destination;
    return QDir(staged.destination).filePath("Contents/MacOS/" + QFileInfo(staged.destination).completeBaseName());
}

std::expected<void, QString> install(const StagedPublish& staged)
{
    if (!staged.bundleRoot.isEmpty()) {
        const QDir bundle(staged.bundleRoot);
        if (!staged.moltenVkLibrary.isEmpty()) {
            if (!QDir().mkpath(bundle.filePath("Contents/Frameworks")))
                return std::unexpected(error("Could not create the staged macOS Frameworks folder."));
            if (auto copied = copyFile(staged.moltenVkLibrary, bundle.filePath("Contents/Frameworks/libMoltenVK.dylib")); !copied)
                return copied;
            if (auto copied = copyFile(staged.moltenVkLicense, bundle.filePath("Contents/Resources/MoltenVK.LICENSE")); !copied)
                return copied;
        }
        const auto executable = bundle.filePath("Contents/MacOS/" + QFileInfo(staged.destination).completeBaseName());
        if (executable != staged.executable) {
            if (auto installed = copyFile(staged.executable, executable); !installed)
                return installed;
        }
        if (!staged.packName.isEmpty()) {
            if (auto installed = copyFile(staged.directory->filePath(staged.packName),
                    bundle.filePath("Contents/Resources/" + staged.packName)); !installed)
                return installed;
        }
        auto output = QFileInfo(staged.destination);
        if (output.isSymLink() || (output.exists() && !QFileInfo(QDir(staged.destination).filePath("Contents/Info.plist")).isFile()))
            return std::unexpected(error("Choose a destination that is empty or contains a macOS app bundle."));
        QDir parent = output.absoluteDir();
        const auto backup = staged.directory->filePath("previous.app");
        const bool exists = output.exists();
        if (exists && !parent.rename(staged.destination, backup))
            return std::unexpected(error("Could not stage the existing app bundle for replacement."));
        if (!parent.rename(staged.bundleRoot, staged.destination)) {
            if (exists && !parent.rename(backup, staged.destination)) {
                staged.directory->setAutoRemove(false);
                return std::unexpected(error("Could not restore the previous app bundle at %1.").arg(backup));
            }
            return std::unexpected(error("Could not install the macOS app bundle."));
        }
        return {};
    }
    if (staged.packName.isEmpty())
        return copyFile(staged.executable, staged.destination);
    const auto packDestination = QFileInfo(staged.destination).absoluteDir().filePath(staged.packName);
    const auto previous = staged.directory->filePath("previous.flowpack");
    QFile prior(packDestination);
    bool hadPack = false;
    if (QFileInfo(packDestination).isSymLink())
        return std::unexpected(error("Choose a publish location without a symbolic link for the asset pack."));
    if (prior.exists()) {
        if (!prior.open(QIODevice::ReadOnly) || prior.read(8) != FLOW_PACK_MAGIC)
            return std::unexpected(error("A different file already exists at %1.").arg(packDestination));
        prior.close();
        if (auto saved = copyFile(packDestination, previous); !saved)
            return saved;
        hadPack = true;
    }
    if (auto result = copyFile(staged.directory->filePath(staged.packName), packDestination); !result)
        return result;
    auto result = copyFile(staged.executable, staged.destination);
    if (!result) {
        if (hadPack) {
            if (auto restored = copyFile(previous, packDestination); !restored)
                return std::unexpected(result.error() + " · " + restored.error());
        } else {
            QFile::remove(packDestination);
        }
    }
    return result;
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

QString compilerDriver()
{
    return configuredClang();
}

} // namespace flow::publishing
