#pragma once

#include "document/storage.h"

#include <QJsonArray>

namespace flow::testing {

inline constexpr int timeoutMs = 30000;

struct Case {
    QString document;
    QString block;
    QString name;
    QString path;
};

inline std::vector<Case> discover(const storage::Sources& sources)
{
    std::vector<Case> result;
    for (std::size_t index = 0; index < sources.documents.size(); ++index) {
        const auto& sheet = sources.documents[index];
        if (sheet.kind != SheetKind::Tests)
            continue;
        for (const auto& block : sheet.blocks)
            if (const auto* test = std::get_if<TestCase>(&block.content))
                result.push_back({QString::fromStdString(sheet.id), QString::fromStdString(block.id),
                    QString::fromStdString(test->name), sources.paths.at(qsizetype(index))});
    }
    return result;
}

inline QJsonObject selector(const Case& test)
{
    return {{"document", test.document}, {"block", test.block}};
}

inline QJsonArray encodeSources(const storage::Sources& sources)
{
    QJsonArray result;
    for (const auto& document : sources.documents)
        result.append(storage::encode(document));
    return result;
}

} // namespace flow::testing
