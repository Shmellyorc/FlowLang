#include "document/document.h"

#include <algorithm>
#include <array>
#include <set>
#include <string_view>
#include <utility>

namespace flow {

namespace {
constexpr std::array<std::string_view, static_cast<std::size_t>(Type::Count)> names{
    "string", "i64", "bool", "i8", "i16", "i32", "u8", "u16", "u32", "u64", "f32", "f64", "char", "json", "void"
};
}

std::string_view typeName(Type type)
{
    const auto index = static_cast<std::size_t>(type);
    return index < names.size() ? names[index] : std::string_view{};
}

std::string_view typeName(const DeclaredType& type)
{
    if (const auto* builtin = std::get_if<Type>(&type))
        return typeName(*builtin);
    return std::get<std::string>(type);
}

std::optional<Type> builtinType(std::string_view name)
{
    for (std::size_t index = 0; index < names.size(); ++index)
        if (names[index] == name)
            return static_cast<Type>(index);
    return std::nullopt;
}

std::string_view defaultValue(const DeclaredType& type)
{
    if (const auto* builtin = std::get_if<Type>(&type)) {
        switch (*builtin) {
        case Type::String: return "\"\"";
        case Type::Boolean: return "false";
        case Type::Character: return "'\\0'";
        case Type::Json: return "Json.Parse(\"\")";
        case Type::Void: return {};
        default: return "0";
        }
    }
    if (const auto outcome = outcomeTypeName(typeName(type)); outcome && outcome->error.empty())
        return "None()";
    return {};
}

std::string_view assignmentName(AssignmentOperation operation)
{
    switch (operation) {
    case AssignmentOperation::Set: return "set";
    case AssignmentOperation::Increase: return "increase";
    case AssignmentOperation::Decrease: return "decrease";
    case AssignmentOperation::Multiply: return "multiply";
    case AssignmentOperation::Divide: return "divide";
    case AssignmentOperation::Toggle: return "toggle";
    case AssignmentOperation::Reset: return "reset";
    }
    return {};
}

std::string_view comparisonName(Comparison comparison)
{
    switch (comparison) {
    case Comparison::Equal: return "==";
    case Comparison::NotEqual: return "!=";
    case Comparison::Less: return "<";
    case Comparison::LessEqual: return "<=";
    case Comparison::Greater: return ">";
    case Comparison::GreaterEqual: return ">=";
    }
    return {};
}

std::string_view collectionName(CollectionKind kind)
{
    switch (kind) {
    case CollectionKind::Array: return "Array";
    case CollectionKind::List: return "List";
    case CollectionKind::Dictionary: return "Dictionary";
    case CollectionKind::Stack: return "Stack";
    case CollectionKind::Queue: return "Queue";
    }
    return {};
}

std::string_view collectionOperationName(CollectionOperation operation)
{
    switch (operation) {
    case CollectionOperation::Append: return "append";
    case CollectionOperation::Set: return "set";
    case CollectionOperation::Remove: return "remove";
    case CollectionOperation::Clear: return "clear";
    case CollectionOperation::Push: return "push";
    case CollectionOperation::Enqueue: return "enqueue";
    case CollectionOperation::Pop: return "pop";
    case CollectionOperation::Dequeue: return "dequeue";
    }
    return {};
}

bool supportsCollectionOperation(CollectionKind kind, CollectionOperation operation)
{
    switch (operation) {
    case CollectionOperation::Append: return kind == CollectionKind::List;
    case CollectionOperation::Set: return kind == CollectionKind::Array || kind == CollectionKind::List || kind == CollectionKind::Dictionary;
    case CollectionOperation::Remove: return kind == CollectionKind::List || kind == CollectionKind::Dictionary;
    case CollectionOperation::Clear: return kind != CollectionKind::Array;
    case CollectionOperation::Push:
    case CollectionOperation::Pop: return kind == CollectionKind::Stack;
    case CollectionOperation::Enqueue:
    case CollectionOperation::Dequeue: return kind == CollectionKind::Queue;
    }
    return false;
}

bool collectionUsesValue(CollectionOperation operation)
{
    return operation == CollectionOperation::Append || operation == CollectionOperation::Set ||
           operation == CollectionOperation::Push || operation == CollectionOperation::Enqueue;
}

std::optional<CollectionTypeName> collectionTypeName(std::string_view name)
{
    const auto trim = [](std::string_view text) {
        const auto first = text.find_first_not_of(" \t\r\n");
        return first == text.npos ? std::string_view{} : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    };
    name = trim(name);
    const auto delimiter = name.find('<');
    if (delimiter == name.npos || !name.ends_with('>'))
        return {};
    auto element = trim(name.substr(delimiter + 1, name.size() - delimiter - 2));
    const auto base = trim(name.substr(0, delimiter));
    if (base == "Array" && !element.empty())
        return CollectionTypeName{CollectionKind::Array, element};
    if (base == "List" && !element.empty())
        return CollectionTypeName{CollectionKind::List, element};
    if (base == "Stack" && !element.empty())
        return CollectionTypeName{CollectionKind::Stack, element};
    if (base == "Queue" && !element.empty())
        return CollectionTypeName{CollectionKind::Queue, element};
    if (base == "Dictionary") {
        const auto comma = element.find(',');
        if (comma != element.npos && trim(element.substr(0, comma)) == "string") {
            element = trim(element.substr(comma + 1));
            if (!element.empty())
                return CollectionTypeName{CollectionKind::Dictionary, element};
        }
    }
    return {};
}

std::optional<OutcomeTypeName> outcomeTypeName(std::string_view name)
{
    const auto trim = [](std::string_view value) {
        const auto first = value.find_first_not_of(" \t\r\n");
        return first == value.npos ? std::string_view{} : value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
    };
    name = trim(name);
    const auto open = name.find('<');
    if (open == name.npos || !name.ends_with('>'))
        return {};
    const auto base = trim(name.substr(0, open));
    const auto items = name.substr(open + 1, name.size() - open - 2);
    if (base != "Optional" && base != "Result")
        return {};
    int depth = 0;
    std::size_t separator = items.npos;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i] == '<')
            ++depth;
        else if (items[i] == '>' && --depth < 0)
            return {};
        else if (items[i] == ',' && depth == 0) {
            if (separator != items.npos)
                return {};
            separator = i;
        }
    }
    if (depth != 0 || (base == "Optional") != (separator == items.npos))
        return {};
    const auto value = trim(items.substr(0, separator));
    const auto error = separator == items.npos ? std::string_view{} : trim(items.substr(separator + 1));
    if (value.empty() || (base == "Result" && error.empty()))
        return {};
    return OutcomeTypeName{value, error};
}

std::string_view sheetExtension(SheetKind kind)
{
    switch (kind) {
    case SheetKind::Flow: return ".flow";
    case SheetKind::Types: return ".types";
    case SheetKind::Module: return ".module";
    }
    return {};
}

std::optional<SheetKind> sheetKind(std::string_view filename)
{
    for (auto kind : {SheetKind::Flow, SheetKind::Types, SheetKind::Module}) {
        const auto extension = sheetExtension(kind);
        if (filename.size() > extension.size() && filename.ends_with(extension))
            return kind;
    }
    return {};
}

bool canExport(const Block& block)
{
    const auto* routine = std::get_if<Routine>(&block.content);
    return (routine && routine->owner.empty()) || std::holds_alternative<Record>(block.content) ||
        std::holds_alternative<Enum>(block.content);
}

bool canDisable(const Block& block)
{
    return isAction(block) || std::holds_alternative<ApplicationStart>(block.content) ||
        (isNested(block) && !std::holds_alternative<Comment>(block.content));
}

bool canInvert(const Block& block)
{
    return std::holds_alternative<Compare>(block.content) || std::holds_alternative<ElseIf>(block.content) ||
        std::holds_alternative<While>(block.content);
}

bool importsModule(const Document& document, std::string_view name)
{
    return std::ranges::find(document.importedModules, name) != document.importedModules.end();
}

bool isNested(const Block& block)
{
    return std::holds_alternative<Compare>(block.content) || std::holds_alternative<ElseIf>(block.content) ||
           std::holds_alternative<Else>(block.content) || std::holds_alternative<Repeat>(block.content) ||
           std::holds_alternative<While>(block.content) || std::holds_alternative<ForRange>(block.content) ||
           std::holds_alternative<ForEach>(block.content) ||
           std::holds_alternative<Group>(block.content) ||
           std::holds_alternative<Comment>(block.content);
}

bool isEvent(const Block& block)
{
    return (isNested(block) && !std::holds_alternative<Comment>(block.content)) || std::holds_alternative<ApplicationStart>(block.content) ||
           std::holds_alternative<Routine>(block.content);
}

bool isAction(const Block& block)
{
    return std::holds_alternative<ConsolePrint>(block.content) || std::holds_alternative<SetGlobal>(block.content) ||
           std::holds_alternative<Local>(block.content) || std::holds_alternative<SetVariable>(block.content) ||
           std::holds_alternative<LoopControl>(block.content) || std::holds_alternative<Invoke>(block.content) ||
           std::holds_alternative<Return>(block.content) || std::holds_alternative<CollectionUpdate>(block.content);
}

namespace {

std::expected<void, std::string> validateBlock(const Block& block, std::set<std::string_view>& ids)
{
    if (block.id.empty() || !ids.insert(block.id).second)
        return std::unexpected("Source blocks must have unique, nonempty IDs.");
    if ((block.disabled && !canDisable(block)) || (block.inverted && !canInvert(block)))
        return std::unexpected("The block does not support its selected behavior.");
    if (!isEvent(block) && (!block.children.empty() || !block.conditions.empty()))
        return std::unexpected("Only events can contain conditions, actions or sub-events.");

    for (const auto& condition : block.conditions) {
        if (!std::holds_alternative<Compare>(condition.content) || !condition.children.empty() ||
            !condition.conditions.empty()) {
            return std::unexpected("An event condition must be a comparison.");
        }
        if (auto result = validateBlock(condition, ids); !result)
            return result;
    }

    if (std::holds_alternative<Else>(block.content) && !block.conditions.empty())
        return std::unexpected("Use Else If to add a condition to an alternative.");

    bool openBranch = false;
    for (const auto& child : block.children) {
        if ((std::holds_alternative<ElseIf>(child.content) || std::holds_alternative<Else>(child.content)) && !openBranch)
            return std::unexpected("Place Else or Else If directly after a comparison event or Else If.");
        openBranch = std::holds_alternative<Compare>(child.content) || std::holds_alternative<ElseIf>(child.content);
        if (!isNested(child) && !isAction(child))
            return std::unexpected("Place an action or sub-event inside this event.");
        if (auto result = validateBlock(child, ids); !result)
            return result;
    }
    return {};
}

const Block* findIn(const std::vector<Block>& blocks, std::string_view id)
{
    for (const auto& block : blocks) {
        if (block.id == id)
            return &block;
        if (const auto* condition = findIn(block.conditions, id))
            return condition;
        if (const auto* child = findIn(block.children, id))
            return child;
    }
    return nullptr;
}

struct Location {
    std::vector<Block>* siblings;
    std::size_t index;
    bool condition;
};

std::optional<Location> locate(std::vector<Block>& blocks, std::string_view id, bool condition = false)
{
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        auto& block = blocks[index];
        if (block.id == id)
            return Location{&blocks, index, condition};
        if (auto found = locate(block.conditions, id, true))
            return found;
        if (auto found = locate(block.children, id))
            return found;
    }
    return std::nullopt;
}

} // namespace

std::expected<void, std::string> validate(const Document& document)
{
    if (document.id.empty())
        return std::unexpected("The source document has no ID.");

    std::set<std::string_view> ids;
    for (const auto& block : document.blocks) {
        if (document.kind == SheetKind::Module && !canExport(block) &&
            !std::holds_alternative<Routine>(block.content) && !std::holds_alternative<Global>(block.content) &&
            !std::holds_alternative<Comment>(block.content))
            return std::unexpected("Modules contain functions, types, globals, and comments.");
        if (block.exported && (document.kind != SheetKind::Module || !canExport(block)))
            return std::unexpected("Only module functions and types can be exported.");
        if (document.kind == SheetKind::Types) {
            const auto* method = std::get_if<Routine>(&block.content);
            if (!std::holds_alternative<Record>(block.content) && !std::holds_alternative<Enum>(block.content) &&
                !std::holds_alternative<Comment>(block.content) && (!method || method->owner.empty()))
                return std::unexpected("Types sheets contain type declarations, their methods, and comments.");
        }
        if (isAction(block) || (isNested(block) && !std::holds_alternative<Comment>(block.content)))
            return std::unexpected("Actions and sub-events must be inside an event.");
        if (auto result = validateBlock(block, ids); !result)
            return result;
    }
    return {};
}

std::expected<void, std::string> validate(const Project& project)
{
    if (project.id.empty() || project.name.empty())
        return std::unexpected("A project must have a name and an ID.");
    std::set<std::string_view> files;
    for (const auto& file : project.sheets) {
        if (!sheetKind(file) || sheetKind(file) == SheetKind::Module ||
            file.find_first_of("<>:\"/\\|?*") != std::string::npos ||
            file.find('\0') != std::string::npos || !files.insert(file).second) {
            return std::unexpected("Project sheets must be distinct .flow or .types files in the project folder.");
        }
    }
    const auto invalid = [](std::string_view path, bool asset) {
        if (path.empty() || path.starts_with('/') || path.find_first_of("<>:\"\\|?*") != path.npos ||
            path.find('\0') != path.npos)
            return true;
        if (!asset)
            return sheetKind(path) != SheetKind::Module;
        return path.starts_with("../") || path.find("/../") != path.npos || path.ends_with("/..") ||
            path == "." || path == "..";
    };
    std::set<std::string_view> imports;
    for (const auto& file : project.imports)
        if (invalid(file, false) || !imports.insert(file).second)
            return std::unexpected("Project imports must be distinct relative .module paths.");
    for (const auto& file : project.assets)
        if (invalid(file, true) || sheetKind(file) || !files.insert(file).second)
            return std::unexpected("Project assets must be distinct files inside the project folder.");
    return {};
}


std::expected<Document, std::string> moveBlock(const Document& document, std::string_view source,
                                               std::string_view target, Placement placement)
{
    if (source == target)
        return document;
    Document result = document;
    auto from = locate(result.blocks, source);
    if (!from)
        return std::unexpected("The selected block is unavailable.");
    auto& item = (*from->siblings)[from->index];
    if (!target.empty() && (findIn(item.children, target) || findIn(item.conditions, target)))
        return std::unexpected("A block cannot move inside its own contents.");

    Block moved = std::move(item);
    from->siblings->erase(from->siblings->begin() + static_cast<std::ptrdiff_t>(from->index));
    return insertBlock(std::move(result), std::move(moved), from->condition, target, placement);
}

std::expected<Document, std::string> insertBlock(Document result, Block moved, bool condition,
                                                 std::string_view target, Placement placement)
{
    if (std::holds_alternative<ApplicationStart>(moved.content) &&
        std::ranges::any_of(result.blocks, [](const Block& block) {
            return std::holds_alternative<ApplicationStart>(block.content);
        })) {
        return std::unexpected("This sheet already contains On Application Start.");
    }
    const auto* global = std::get_if<Global>(&moved.content);
    if (global && result.kind == SheetKind::Flow &&
        (target.empty() || !findIn(result.blocks, target) ||
         !std::holds_alternative<Global>(findIn(result.blocks, target)->content))) {
        const auto afterGlobals = std::ranges::find_if(result.blocks, [](const Block& block) {
            return !std::holds_alternative<Global>(block.content);
        });
        result.blocks.insert(afterGlobals, std::move(moved));
    } else if (target.empty()) {
        if (condition || (isNested(moved) && !std::holds_alternative<Comment>(moved.content)) || isAction(moved))
            return std::unexpected("Move this block inside a compatible event.");
        result.blocks.push_back(std::move(moved));
    } else {
        auto destination = locate(result.blocks, target);
        if (!destination)
            return std::unexpected("The destination is unavailable.");
        auto& around = (*destination->siblings)[destination->index];
        if (placement == Placement::Inside || placement == Placement::InsideEnd) {
            if (destination->condition || !isEvent(around) || (!condition && !isAction(moved) && !isNested(moved)))
                return std::unexpected("This destination cannot contain that block.");
            if (condition) {
                around.conditions.push_back(std::move(moved));
            } else {
                around.children.push_back(std::move(moved));
            }
        } else {
            if (condition != destination->condition)
                return std::unexpected("Drop a condition beside another condition or into an event.");
            const auto offset = destination->index + (placement == Placement::After);
            destination->siblings->insert(destination->siblings->begin() + static_cast<std::ptrdiff_t>(offset),
                                          std::move(moved));
        }
    }
    std::stable_partition(result.blocks.begin(), result.blocks.end(), [](const Block& block) {
        return std::holds_alternative<Global>(block.content);
    });
    if (const auto checked = validate(result); !checked)
        return std::unexpected(checked.error());
    return result;
}

const Block* findBlock(const Document& document, std::string_view id)
{
    return findIn(document.blocks, id);
}

Block* findBlock(Document& document, std::string_view id)
{
    return const_cast<Block*>(findBlock(std::as_const(document), id));
}

} // namespace flow
