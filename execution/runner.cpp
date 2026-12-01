#include "compiler/native.h"
#include "document/storage.h"
#include "runtime/runtime.h"
#include "execution/debugger.h"
#include "execution/jitcache.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTemporaryFile>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <iostream>
#include <iterator>

namespace {

int fail(const QString& code, const QString& message, const flow::SourceLocation& location = {})
{
    const QJsonObject error{{"code", code}, {"message", message},
        {"document", QString::fromStdString(location.documentId)},
        {"block", QString::fromStdString(location.blockId)}};
    std::cerr << QJsonDocument(error).toJson(QJsonDocument::Compact).toStdString() << '\n';
    return EXIT_FAILURE;
}

const flow::Program* activeTest = nullptr;
std::FILE* assertionCapture = nullptr;
QString actualValue;
std::unique_ptr<QTemporaryFile> captureFile;

void startAssertionCapture()
{
    captureFile = std::make_unique<QTemporaryFile>(QStringLiteral(".flowlang-assertion-XXXXXX"));
    if (!captureFile->open())
        return;
    const auto name = QFileInfo(captureFile->fileName()).fileName().toUtf8();
    captureFile->close();
    assertionCapture = std::fopen(name.constData(), "w+b");
}

QString takeAssertionValue()
{
    if (!assertionCapture) {
        captureFile.reset();
        return QStringLiteral("<unavailable>");
    }
    std::rewind(assertionCapture);
    char data[8192];
    const auto size = std::fread(data, 1, sizeof(data), assertionCapture);
    const bool truncated = size == sizeof(data) && std::fgetc(assertionCapture) != EOF;
    std::fclose(assertionCapture);
    assertionCapture = nullptr;
    captureFile.reset();
    auto value = QString::fromUtf8(data, qsizetype(size));
    if (truncated)
        value += QStringLiteral("…");
    return value;
}

void assertionResult(std::uint64_t index, int phase)
{
    if (phase == 0) {
        startAssertionCapture();
    } else if (phase == 1) {
        actualValue = takeAssertionValue();
        startAssertionCapture();
    } else {
        const auto expected = takeAssertionValue();
        const auto& assertion = activeTest->assertions.at(index);
        const QJsonObject event{{"message", QString::fromStdString(assertion.label)},
            {"actual", actualValue}, {"expected", expected},
            {"document", QString::fromStdString(assertion.location.documentId)},
            {"block", QString::fromStdString(assertion.location.blockId)}};
        std::cerr << "@flowtest " << QJsonDocument(event).toJson(QJsonDocument::Compact).toStdString() << '\n';
    }
}

void testConsolePart(int format, uint64_t bits, const char* text, uint64_t length)
{
    if (assertionCapture)
        flow_console_part_to(assertionCapture, format, bits, text, length);
    else if (!captureFile)
        flow_console_part(format, bits, text, length);
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    const bool testing = argc > 1 && std::string_view(argv[1]) == "--test";
    const bool debugging = argc > 1 && std::string_view(argv[1]) == "--debug";
    const bool interactive = debugging || (argc > 1 && std::string_view(argv[1]) == "--interactive");
    std::cin.tie(nullptr);
    std::string input;
    if (interactive || testing)
        std::getline(std::cin, input);
    else
        input.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>{});
    const auto payload = QJsonDocument::fromJson(QByteArray::fromStdString(input));
    const auto request = payload.object();
    const bool structured = interactive || testing;
    const auto sources = structured ? request["sources"].toArray() : payload.array();
    if (structured ? !request["sources"].isArray() : !payload.isArray())
        return fail("FL101", "The execution host did not receive source documents.");
    std::vector<flow::Document> documents;
    for (const auto& item : sources) {
        auto document = flow::storage::decodeDocument(item.toObject());
        if (!document)
            return fail("FL102", document.error());
        documents.push_back(std::move(*document));
    }
    std::optional<flow::RunScenes> scenePreview;
    QByteArray previewSaveFolder;
    if (const auto value = request["scenePreview"]; interactive && !value.isUndefined()) {
        const auto preview = value.toObject();
        if (!preview["name"].isString() || !preview["arguments"].isArray())
            return fail("FL101", "The execution host did not receive a valid scene preview.");
        scenePreview = flow::RunScenes{preview["name"].toString().toStdString()};
        previewSaveFolder = preview["saveFolder"].toString().toUtf8();
        for (const auto& argument : preview["arguments"].toArray()) {
            if (!argument.isString())
                return fail("FL101", "The execution host did not receive valid scene arguments.");
            scenePreview->arguments.push_back(argument.toString().toStdString());
        }
    }
    std::optional<flow::SourceLocation> test;
    if (testing || request.contains("test")) {
        const auto selector = request["test"].toObject();
        if (!selector["document"].isString() || !selector["block"].isString() || scenePreview)
            return fail("FL040", "The execution host did not receive a valid test selection.");
        test = flow::SourceLocation{selector["document"].toString().toStdString(),
            selector["block"].toString().toStdString()};
    }
    auto program = flow::analyze(documents, debugging, scenePreview ? &*scenePreview : nullptr, test ? &*test : nullptr);
    if (!program)
        return fail(QString::fromStdString(program.error().code),
                    QString::fromStdString(program.error().message), program.error().location);
    std::unique_ptr<QTemporaryDir> scratch;
    QByteArray assets, saves;
    const auto originalDirectory = QDir::currentPath();
    if (test) {
        auto folder = request["testScratch"].toString();
        if (folder.isEmpty()) {
            scratch = std::make_unique<QTemporaryDir>();
            if (scratch->isValid())
                folder = scratch->path();
        }
        if (folder.isEmpty() || !QDir::setCurrent(folder))
            return fail("FL040", "Could not create an isolated working folder.", *test);
        assets = originalDirectory.toUtf8();
        saves = QDir(folder).filePath("saves").toUtf8();
        flow_standard_set_path_overrides(assets.constData(), assets.size(), saves.constData(), saves.size());
        activeTest = &*program;
    }
    if (!previewSaveFolder.isEmpty())
        flow_standard_set_path_overrides(nullptr, 0, previewSaveFolder.constData(), previewSaveFolder.size());
    if (request.contains("gameWindow")) {
        program->gameWindow = flow::storage::decodeGameWindow(request["gameWindow"].toObject());
        if (!program->gameWindow)
            return fail("FL101", "The execution host did not receive valid game window settings.");
    }
    program->profile = interactive && !debugging && request["profile"].toBool();
    program->inspectScenes = interactive && !test && !program->profile && request["inspectScenes"].toBool() &&
        !program->sceneFunctions.empty();
    std::optional<flow::JitObjectCache> cache;
    if (const auto manifest = request["projectCache"].toString();
        interactive && !test && !program->profile && !manifest.isEmpty()) {
        QJsonObject inputs{{"sources", sources}, {"debug", debugging}, {"inspectScenes", program->inspectScenes}};
        if (program->usesGameRuntime && program->gameWindow)
            inputs["gameWindow"] = request["gameWindow"];
        if (scenePreview) {
            auto preview = request["scenePreview"].toObject();
            preview.remove("saveFolder");
            inputs["scenePreview"] = preview;
        }
        cache = flow::execution::projectJitCache(originalDirectory, manifest,
            QJsonDocument(inputs).toJson(QJsonDocument::Compact), *program);
    }
    const flow::RuntimeSymbols runtime{flow_initialize, flow_runtime_status, flow_print_string,
        flow_print_i64, flow_print_bool, flow_print_u64, flow_print_real, flow_print_char,
        flow_equal_string, flow_allocate, flow_add_root, flow_remove_root, flow_division_error,
        flow_collection_new, flow_collection_count, flow_collection_append,
        flow_collection_at, flow_collection_lookup, flow_collection_contains,
        flow_collection_remove_at, flow_collection_remove_key, flow_collection_clear,
        flow_collection_snapshot, flow_collection_key_at, flow_collection_key_length, flow_standard_call,
        flow_range_step_error, test ? testConsolePart : flow_console_part, flow_outcome_error, flow_event_dispatch,
        flow_scene_stack_limit, flow_scene_clock, test ? assertionResult : nullptr
#ifdef FLOWLANG_HAS_GAME_RUNTIME
        , flow_game_call, flow_game_configure
#endif
    };
    const auto result = interactive ?
        flow::execution::interactive(*program, runtime, request["breakpoints"].toArray(),
            request["breakOnEntry"].toBool(), cache ? &*cache : nullptr) :
        flow::execute(*program, runtime);
    if (test)
        QDir::setCurrent(originalDirectory);
    if (!result)
        return fail("FL103", QString::fromStdString(result.error()), test.value_or(flow::SourceLocation{}));
    return *result;
}
