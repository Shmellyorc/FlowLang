#include "compiler/refactor.h"

#include "compiler/expression.h"

#include <algorithm>
#include <map>
#include <set>

namespace flow {
namespace {

template<class Callback>
void visitExpressions(Block& block, const Callback& visit)
{
    std::visit([&](auto& item) {
        using T = std::remove_cvref_t<decltype(item)>;
        if constexpr (std::is_same_v<T, Global>) visit(item.initializer);
        else if constexpr (std::is_same_v<T, Local>) visit(item.declaration.initializer);
        else if constexpr (std::is_same_v<T, ConsolePrint>) visit(item.argument);
        else if constexpr (std::is_same_v<T, Compare>) { visit(item.left); visit(item.right); }
        else if constexpr (std::is_same_v<T, If> || std::is_same_v<T, ElseIf> || std::is_same_v<T, While>) visit(item.test);
        else if constexpr (std::is_same_v<T, Match>) visit(item.subject);
        else if constexpr (std::is_same_v<T, Repeat>) visit(item.count);
        else if constexpr (std::is_same_v<T, ForRange>) { visit(item.start); visit(item.end); visit(item.step); }
        else if constexpr (std::is_same_v<T, ForEach>) visit(item.collection);
        else if constexpr (std::is_same_v<T, SetGlobal> || std::is_same_v<T, Return> || std::is_same_v<T, Unwrap>) visit(item.value);
        else if constexpr (std::is_same_v<T, SetVariable>) { visit(item.target); visit(item.value); }
        else if constexpr (std::is_same_v<T, CollectionUpdate>) { visit(item.collection); visit(item.index); visit(item.value); }
        else if constexpr (std::is_same_v<T, Assertion>) { visit(item.actual); visit(item.expected); visit(item.tolerance); }
        else if constexpr (std::is_same_v<T, EventAction>) { visit(item.key); visit(item.argument); }
        else if constexpr (std::is_same_v<T, Invoke>) {
            visit(item.target);
            visit(item.destination);
            for (auto& argument : item.arguments)
                visit(argument);
            for (auto& name : item.argumentNames)
                visit(name);
        } else if constexpr (std::is_same_v<T, PopScene>) {
            visit(item.value);
        } else if constexpr (std::is_same_v<T, SceneTimer>) {
            visit(item.seconds);
        } else if constexpr (std::is_same_v<T, RunScenes> || std::is_same_v<T, GoToScene>) {
            if constexpr (std::is_same_v<T, GoToScene>) visit(item.destination);
            for (auto& argument : item.arguments)
                visit(argument);
        } else if constexpr (std::is_same_v<T, Routine> || std::is_same_v<T, Scene> || std::is_same_v<T, Record>) {
            auto& parameters = [&]() -> auto& {
                if constexpr (!std::is_same_v<T, Record>) return item.parameters;
                else return item.fields;
            }();
            for (auto& parameter : parameters)
                if (parameter.initializer)
                    visit(*parameter.initializer);
        }
    }, block.content);
}

} // namespace

AssetPathChanges relocateAssetPath(Document& document, std::string_view from, std::string_view quotedDestination)
{
    AssetPathChanges result;
    const auto isOldPath = [from](std::string_view path) {
        while (path.starts_with("./"))
            path.remove_prefix(2);
        return path == from;
    };
    const auto assetCall = [](std::string_view target) {
        constexpr std::string_view readers[]{"Path.Asset", "Path.AssetOnDisk", "Raylib.LoadTexture", "Raylib.LoadImage",
            "Raylib.LoadSound", "Raylib.LoadFont", "Raylib.LoadMusicStream"};
        return std::ranges::find(readers, target) != std::end(readers);
    };
    const auto walk = [&](const auto& self, Block& block) -> void {
        bool edited = false;
        bool review = false;
        const auto* invoke = std::get_if<Invoke>(&block.content);
        const auto* directArgument = invoke && assetCall(invoke->target) && invoke->arguments.size() == 1 ?
            &invoke->arguments.front() : nullptr;
        visitExpressions(block, [&](std::string& source) {
            if (&source == directArgument && isOldPath(source)) {
                source = quotedDestination;
                edited = true;
                return;
            }
            const auto syntax = parseExpression(source);
            if (!syntax) {
                review |= source.find(from) != source.npos || source.find("Path.Asset") != source.npos;
                return;
            }
            std::vector<std::pair<std::size_t, std::size_t>> replacements;
            const auto examine = [&](const auto& visit, const Syntax& node, bool assetArgument) -> void {
                if (assetArgument && node.kind == SyntaxKind::String && isOldPath(node.text)) {
                    replacements.emplace_back(std::size_t(node.token.data() - source.data()), node.token.size());
                    return;
                }
                if (assetArgument && node.kind != SyntaxKind::String &&
                    !(node.kind == SyntaxKind::Call && !node.children.empty() && assetCall(syntaxName(node.children.front()))))
                    review = true;
                if (node.kind == SyntaxKind::String && isOldPath(node.text))
                    review = true;
                const bool readsAsset = node.kind == SyntaxKind::Call && !node.children.empty() &&
                    assetCall(syntaxName(node.children.front()));
                for (std::size_t i = 0; i < node.children.size(); ++i)
                    visit(visit, node.children[i], readsAsset && i == 1);
            };
            examine(examine, *syntax, &source == directArgument);
            if (replacements.empty())
                return;
            std::ranges::sort(replacements, std::greater{});
            for (const auto& [offset, size] : replacements)
                source.replace(offset, size, quotedDestination);
            edited = true;
        });
        if (edited)
            result.updatedBlocks.push_back(block.id);
        if (review)
            result.reviewBlocks.push_back(block.id);
        for (auto& condition : block.conditions)
            self(self, condition);
        for (auto& child : block.children)
            self(self, child);
    };
    for (auto& block : document.blocks)
        walk(walk, block);
    return result;
}

std::optional<SourceLocation> containingTest(const Document& document, std::string_view blockId)
{
    if (document.kind != SheetKind::Tests)
        return std::nullopt;
    const auto contains = [&](const auto& self, const Block& block) -> bool {
        return block.id == blockId || std::ranges::any_of(block.children, [&](const Block& child) { return self(self, child); });
    };
    for (const auto& block : document.blocks)
        if (std::holds_alternative<TestCase>(block.content) && contains(contains, block))
            return SourceLocation{document.id, block.id};
    return std::nullopt;
}

std::expected<std::vector<ReferenceUse>, Diagnostic> refactorSymbol(
    std::vector<Document>& documents, const SymbolQuery& query, std::string_view replacement, const SourceLocation* test)
{
    auto document = std::ranges::find(documents, query.definition.documentId, &Document::id);
    auto* block = document == documents.end() ? nullptr : findBlock(*document, query.definition.blockId);
    std::string* name = nullptr;
    if (block) {
        if (query.binding) {
            if (query.field) {
                auto* parameters = [&]() -> std::vector<Parameter>* {
                    if (auto* routine = std::get_if<Routine>(&block->content)) return &routine->parameters;
                    if (auto* scene = std::get_if<Scene>(&block->content)) return &scene->parameters;
                    return nullptr;
                }();
                if (parameters) {
                    const auto parameter = std::ranges::find(*parameters, *query.field, &Parameter::name);
                    if (parameter != parameters->end()) name = &parameter->name;
                }
            } else if (auto* local = std::get_if<Local>(&block->content)) {
                name = &local->declaration.name;
            } else if (auto* unwrap = std::get_if<Unwrap>(&block->content)) {
                name = &unwrap->name;
            } else if (auto* call = std::get_if<Invoke>(&block->content); call && call->declareResult) {
                name = &call->destination;
            }
        } else if (query.field) {
            if (auto* record = std::get_if<Record>(&block->content)) {
                const auto field = std::ranges::find(record->fields, *query.field, &Parameter::name);
                if (field != record->fields.end())
                    name = &field->name;
            }
        } else if (auto* routine = std::get_if<Routine>(&block->content)) {
            name = &routine->name;
        }
    }
    if (!name || (!replacement.empty() && !validIdentifier(replacement)))
        return std::unexpected(Diagnostic{"FL025", "Choose a declaration and a valid name.", query.definition});
    const auto tokens = references(documents, query, test);
    if (!tokens)
        return std::unexpected(tokens.error());

    std::set<std::uintptr_t> positions;
    for (const auto token : *tokens)
        positions.insert(reinterpret_cast<std::uintptr_t>(token.data()));

    std::vector<ReferenceUse> uses;
    std::map<std::string*, std::vector<std::size_t>> edits;
    for (auto& source : documents) {
        const auto walk = [&](const auto& self, Block& item) -> void {
            visitExpressions(item, [&](std::string& expression) {
                const auto start = reinterpret_cast<std::uintptr_t>(expression.data());
                const auto end = start + expression.size();
                auto at = positions.lower_bound(start);
                if (at == positions.end() || *at >= end)
                    return;
                auto& offsets = edits[&expression];
                for (; at != positions.end() && *at < end; ++at)
                    offsets.push_back(*at - start);
                uses.push_back({{source.id, item.id}, expression, offsets.size()});
            });
            for (auto& condition : item.conditions)
                self(self, condition);
            for (auto& child : item.children)
                self(self, child);
        };
        for (auto& root : source.blocks)
            walk(walk, root);
    }
    if (!replacement.empty() && replacement != *name) {
        const auto oldName = *name;
        const std::string newName(replacement);
        std::map<std::string*, std::string> originals;
        for (auto& [expression, offsets] : edits) {
            originals.emplace(expression, *expression);
            for (auto it = offsets.rbegin(); it != offsets.rend(); ++it)
                expression->replace(*it, oldName.size(), newName);
        }
        *name = newName;
        auto updated = analyze(documents, false, nullptr, test);
        if (updated && query.binding) {
            auto renamed = query;
            if (renamed.field)
                renamed.field = newName;
            const auto after = references(documents, renamed, test);
            std::set<std::uintptr_t> expected;
            for (const auto& [expression, offsets] : edits) {
                auto position = reinterpret_cast<std::uintptr_t>(expression->data());
                for (const auto offset : offsets) {
                    expected.insert(position + offset);
                    position += newName.size();
                    position -= oldName.size();
                }
            }
            std::set<std::uintptr_t> actual;
            if (after)
                for (const auto token : *after)
                    actual.insert(reinterpret_cast<std::uintptr_t>(token.data()));
            if (!after || actual != expected)
                updated = std::unexpected(Diagnostic{"FL025", "That name would change which variable an expression refers to.", query.definition});
        }
        if (!updated) {
            for (auto& [expression, original] : originals)
                *expression = std::move(original);
            *name = oldName;
            return std::unexpected(updated.error());
        }
    }
    return uses;
}

} // namespace flow
