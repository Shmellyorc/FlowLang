#pragma once

#include "compiler/analysis.h"

namespace flow {

struct AssetPathChanges {
    std::vector<std::string> updatedBlocks;
    std::vector<std::string> reviewBlocks;
};

AssetPathChanges relocateAssetPath(Document& document, std::string_view from, std::string_view quotedDestination);

struct ReferenceUse {
    SourceLocation location;
    std::string expression;
    std::size_t occurrences;
};

std::optional<SourceLocation> containingTest(const Document& document, std::string_view blockId);

std::expected<std::vector<ReferenceUse>, Diagnostic> refactorSymbol(
    std::vector<Document>& documents, const SymbolQuery& query, std::string_view replacement = {},
    const SourceLocation* test = nullptr);

} // namespace flow
