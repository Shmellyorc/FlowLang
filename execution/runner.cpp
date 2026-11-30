#include "compiler/native.h"
#include "document/storage.h"
#include "runtime/runtime.h"
#include "execution/debugger.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <cstdlib>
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

} // namespace

int main(int argc, char* argv[])
{
    const bool debugging = argc > 1 && std::string_view(argv[1]) == "--debug";
    const bool interactive = debugging || (argc > 1 && std::string_view(argv[1]) == "--interactive");
    std::cin.tie(nullptr);
    std::string input;
    if (interactive)
        std::getline(std::cin, input);
    else
        input.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>{});
    const auto payload = QJsonDocument::fromJson(QByteArray::fromStdString(input));
    const auto request = payload.object();
    const auto sources = interactive ? request["sources"].toArray() : payload.array();
    if (interactive ? !request["sources"].isArray() : !payload.isArray())
        return fail("FL101", "The execution host did not receive source documents.");
    std::vector<flow::Document> documents;
    for (const auto& item : sources) {
        auto document = flow::storage::decodeDocument(item.toObject());
        if (!document)
            return fail("FL102", document.error());
        documents.push_back(std::move(*document));
    }
    auto program = flow::analyze(documents, debugging);
    if (!program)
        return fail(QString::fromStdString(program.error().code),
                    QString::fromStdString(program.error().message), program.error().location);
    program->profile = interactive && !debugging && request["profile"].toBool();
    const flow::RuntimeSymbols runtime{flow_initialize, flow_runtime_status, flow_print_string,
        flow_print_i64, flow_print_bool, flow_print_u64, flow_print_real, flow_print_char,
        flow_equal_string, flow_allocate, flow_add_root, flow_remove_root, flow_division_error,
        flow_collection_new, flow_collection_count, flow_collection_append,
        flow_collection_at, flow_collection_lookup, flow_collection_contains,
        flow_collection_remove_at, flow_collection_remove_key, flow_collection_clear,
        flow_collection_snapshot, flow_collection_key_at, flow_collection_key_length, flow_standard_call,
        flow_range_step_error, flow_console_part, flow_outcome_error};
    const auto result = interactive ?
        flow::execution::interactive(*program, runtime, request["breakpoints"].toArray()) : flow::execute(*program, runtime);
    if (!result)
        return fail("FL103", QString::fromStdString(result.error()));
    return *result;
}
