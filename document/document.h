#pragma once

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace flow {

struct Comment {
    std::string text;
    bool operator==(const Comment&) const = default;
};

enum class Type {
    String, Integer, Boolean, I8, I16, I32, U8, U16, U32, U64, F32, F64, Character, Json, Void, Count
};

using DeclaredType = std::variant<Type, std::string>;

struct Parameter {
    std::string name;
    DeclaredType type;
    bool operator==(const Parameter&) const = default;
};

struct Global {
    std::string name;
    DeclaredType type;
    std::string initializer;
    bool operator==(const Global&) const = default;
};

struct ApplicationStart {
    bool operator==(const ApplicationStart&) const = default;
};

struct ConsolePrint {
    std::string argument;
    bool operator==(const ConsolePrint&) const = default;
};

enum class Comparison { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };

struct Compare {
    std::string left;
    Comparison operation;
    std::string right;
    bool operator==(const Compare&) const = default;
};

struct ElseIf {
    std::string test;
    bool operator==(const ElseIf&) const = default;
};

struct Else {
    bool operator==(const Else&) const = default;
};

struct SetGlobal {
    std::string name;
    std::string value;
    bool operator==(const SetGlobal&) const = default;
};

struct Local {
    Global declaration;
    bool operator==(const Local&) const = default;
};

enum class AssignmentOperation { Set, Increase, Decrease, Multiply, Divide, Toggle, Reset };

struct SetVariable {
    std::string target;
    std::string value;
    AssignmentOperation operation = AssignmentOperation::Set;
    bool operator==(const SetVariable&) const = default;
};

struct Repeat {
    std::string count;
    std::string index;
    bool operator==(const Repeat&) const = default;
};

struct ForRange {
    std::string start;
    std::string end;
    std::string step;
    std::string index;
    bool operator==(const ForRange&) const = default;
};

struct While {
    std::string test;
    bool operator==(const While&) const = default;
};

struct Group {
    std::string name;
    bool operator==(const Group&) const = default;
};

enum class LoopControl { Break, Continue };

struct Record {
    std::string name;
    bool byValue;
    std::vector<Parameter> fields;
    bool operator==(const Record&) const = default;
};

struct Routine {
    std::string name;
    std::string owner;
    DeclaredType result = Type::Void;
    std::vector<Parameter> parameters;
    bool operator==(const Routine&) const = default;
};

struct Invoke {
    std::string target;
    std::vector<std::string> arguments;
    std::string destination;
    bool operator==(const Invoke&) const = default;
};

struct Return {
    std::string value;
    bool operator==(const Return&) const = default;
};

struct Enum {
    std::string name;
    std::vector<std::string> members;
    bool operator==(const Enum&) const = default;
};

enum class CollectionKind { Array, List, Dictionary, Stack, Queue };
enum class CollectionOperation { Append, Set, Remove, Clear, Push, Enqueue, Pop, Dequeue };

struct CollectionTypeName {
    CollectionKind kind;
    std::string_view element;
};

struct OutcomeTypeName {
    std::string_view value;
    std::string_view error;
};

struct CollectionUpdate {
    CollectionOperation operation;
    std::string collection;
    std::string index;
    std::string value;
    bool operator==(const CollectionUpdate&) const = default;
};

struct ForEach {
    std::string collection;
    std::string item;
    std::string index;
    bool operator==(const ForEach&) const = default;
};

enum class SheetKind { Flow, Types, Module };

using BlockContent = std::variant<Comment, Global, ApplicationStart, ConsolePrint, Compare, SetGlobal,
    Local, SetVariable, Repeat, While, Group, LoopControl, Record, Routine, Invoke, Return, Enum, CollectionUpdate, ForEach, ElseIf, Else, ForRange>;

struct Block {
    std::string id;
    BlockContent content;
    std::vector<Block> children;
    std::vector<Block> conditions;
    bool exported = false;
    bool disabled = false;
    bool inverted = false;
    std::string description;
    std::string notes;
    bool operator==(const Block&) const = default;
};

struct Document {
    std::string id;
    std::vector<Block> blocks;
    SheetKind kind = SheetKind::Flow;
    std::string module;
    std::vector<std::string> imports;
    std::vector<std::string> importedModules;
    bool operator==(const Document&) const = default;
};

struct Project {
    std::string id;
    std::string name;
    std::vector<std::string> sheets;
    std::vector<std::string> imports;
    std::vector<std::string> assets;
    bool operator==(const Project&) const = default;
};

std::string_view typeName(Type type);
std::string_view typeName(const DeclaredType& type);
std::optional<Type> builtinType(std::string_view name);
std::string_view defaultValue(const DeclaredType& type);
std::string_view assignmentName(AssignmentOperation operation);
std::string_view comparisonName(Comparison comparison);
bool isEvent(const Block& block);
bool isAction(const Block& block);
bool isNested(const Block& block);
std::optional<CollectionTypeName> collectionTypeName(std::string_view name);
std::optional<OutcomeTypeName> outcomeTypeName(std::string_view name);
std::string_view collectionName(CollectionKind kind);
std::string_view collectionOperationName(CollectionOperation operation);
bool supportsCollectionOperation(CollectionKind kind, CollectionOperation operation);
bool collectionUsesValue(CollectionOperation operation);
std::optional<SheetKind> sheetKind(std::string_view filename);
std::string_view sheetExtension(SheetKind kind);
bool canExport(const Block& block);
bool canDisable(const Block& block);
bool canInvert(const Block& block);
bool importsModule(const Document& document, std::string_view name);

enum class Placement { Before, After, Inside, InsideEnd };
std::expected<Document, std::string> insertBlock(Document document, Block block, bool condition,
                                                 std::string_view target, Placement placement);
std::expected<Document, std::string> moveBlock(const Document& document, std::string_view source,
                                               std::string_view target, Placement placement);
std::expected<void, std::string> validate(const Document& document);
std::expected<void, std::string> validate(const Project& project);
Block* findBlock(Document& document, std::string_view id);
const Block* findBlock(const Document& document, std::string_view id);

} // namespace flow
