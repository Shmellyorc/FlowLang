#pragma once

#include "document/document.h"

#include <map>
#include <cstdint>
#include <deque>
#include <span>

namespace flow {

struct SourceLocation {
    std::string documentId;
    std::string blockId;
};

struct Diagnostic {
    std::string code;
    std::string message;
    SourceLocation location;
    std::optional<std::string> expression;
    std::optional<std::size_t> argument;
};

struct SymbolQuery {
    SourceLocation definition;
    std::optional<std::string> field;
    bool binding = false;
};

enum class ValueKind { Scalar, Record, Enum, Collection };

struct ValueType {
    Type scalar;
    ValueKind kind = ValueKind::Scalar;
    std::size_t index = 0;
    constexpr ValueType(Type scalar = Type::Void) : scalar(scalar) {}
    static constexpr ValueType indexed(ValueKind kind, std::size_t index)
    {
        ValueType result;
        result.kind = kind;
        result.index = index;
        return result;
    }
    constexpr bool isRecord() const { return kind == ValueKind::Record; }
    constexpr bool isEnum() const { return kind == ValueKind::Enum; }
    constexpr bool isCollection() const { return kind == ValueKind::Collection; }
    bool operator==(const ValueType&) const = default;
};

int integerBits(ValueType type);
bool isUnsigned(ValueType type);
bool isFloat(ValueType type);
bool isNumeric(ValueType type);

struct Variable {
    bool global;
    std::size_t index;
};

enum class Opcode {
    Negate, Not, Add, Subtract, Multiply, Divide, Remainder, And, Or,
    Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, Convert, Clamp, Construct, Member, Call,
    CollectionCreate, CollectionIndex, CollectionCount, CollectionContainsKey, CollectionPeek, CollectionTake, StandardCall, Outcome, CheckedConvert, EnumName, EnumParse
};

struct Expression;

struct Operation {
    Opcode opcode;
    std::vector<Expression> operands;
    std::size_t index = 0;
    std::vector<std::size_t> argumentSlots;
};

struct Expression {
    ValueType type;
    std::variant<std::string, std::uint64_t, double, bool, Variable, Operation> value;
    std::optional<std::size_t> debugPoint;
};

struct Address {
    Variable variable;
    ValueType type;
    std::vector<std::size_t> fields;
};

struct DebugBinding {
    std::string name;
    std::string typeName;
    Address address;
    std::vector<std::pair<Address, bool>> guards;
};

struct DebugPoint {
    SourceLocation location;
    std::vector<DebugBinding> bindings;
    std::string detail;
    bool breakable = true;
};

struct Store {
    Address target;
    Expression value;
    std::optional<Opcode> update;
};

struct Branch {
    Expression test;
};

struct Loop {
    Expression testOrCount;
    std::optional<Variable> counter;
    std::optional<std::size_t> recheck;
};

struct RangeLoop {
    Expression start;
    Expression end;
    Expression step;
    Variable index;
    std::optional<std::size_t> recheck;
};

struct CollectionChange {
    CollectionOperation operation;
    Expression collection;
    std::optional<Expression> index;
    std::optional<Expression> value;
};

struct CollectionLoop {
    Expression collection;
    Variable item;
    std::optional<Variable> index;
    std::optional<std::size_t> recheck;
};

struct ReturnValue {
    std::optional<Expression> value;
};

struct Evaluate {
    Expression expression;
};

struct EventDispatch {
    EventOperation operation;
    Expression key;
    std::size_t signature;
    std::optional<std::size_t> function;
    std::optional<Expression> payload;
};

struct Scope {};
struct Statement;
struct TickScene {
    std::vector<Statement> draw;
    std::vector<Statement> suspend;
    std::vector<Statement> resume;
};
struct CallScenes { std::size_t scene; std::vector<Expression> arguments; };

inline constexpr std::int32_t noSceneRequest = -1;
inline constexpr std::int32_t stopSceneStack = -2;
inline constexpr std::int32_t popScene = -3;
inline constexpr std::int32_t pushSceneOffset = 1 << 30;
inline constexpr unsigned sceneStackLimit = 64;

struct ChangeScene {
    std::int32_t request;
    std::vector<Expression> arguments;
    std::optional<Address> destination;
    std::optional<Expression> returned;
};

struct SetSceneTimer {
    Address target;
    std::optional<Expression> seconds;
    bool repeat = false;
};

struct TestAssertion {
    AssertionKind kind;
    Expression actual;
    std::optional<Expression> expected;
    std::optional<Expression> tolerance;
    std::size_t index;
};
struct AssertionSource {
    SourceLocation location;
    std::string label;
};

struct Statement {
    std::variant<Expression, Store, Branch, Loop, LoopControl, Scope, ReturnValue, Evaluate, CollectionChange,
        CollectionLoop, RangeLoop, EventDispatch, Defer, TickScene, CallScenes, ChangeScene, SetSceneTimer, TestAssertion> content;
    std::vector<Statement> children;
    std::vector<Statement> otherwise;
    std::optional<std::size_t> debugPoint;
};

struct RecordType {
    std::string name;
    bool byValue;
    std::vector<std::string> names;
    std::vector<ValueType> fields;
    bool outcome = false;
};

struct Function {
    std::vector<ValueType> parameters;
    ValueType result;
    std::vector<ValueType> locals;
    std::vector<Statement> body;
    std::string name;
    SourceLocation location;
    std::string nativeSymbol;
    std::size_t nativeModule = 0;
    std::string scene;
    std::vector<std::string> sceneParameters;
    SourceLocation sceneUpdate;
    SourceLocation sceneDraw;
    std::optional<ValueType> sceneResult;
    std::optional<Variable> sceneDeltaTime;
    std::vector<Address> sceneTimers;
    std::string nativeAssetSymbol;
};

struct NativeDependency {
    std::string name;
    std::string document;
    NativeModule binding;
};

struct ResolvedCollection {
    CollectionKind kind;
    ValueType item;
    bool operator==(const ResolvedCollection&) const = default;
};

struct ResolvedEnum {
    std::string name;
    std::vector<std::string> members;
    std::vector<std::uint64_t> values;
};

struct ResolvedCall {
    SourceLocation location;
    SourceLocation definition;
    std::vector<Parameter> parameters;
    DeclaredType result;
    std::string name;
};

struct Program {
    std::deque<RecordType> records;
    std::vector<ResolvedEnum> enums;
    std::vector<ResolvedCollection> collections;
    std::deque<Function> functions;
    std::vector<Expression> globals;
    std::vector<ValueType> locals;
    std::vector<Statement> body;
    std::vector<DebugPoint> debugPoints;
    bool profile = false;
    bool inspectScenes = false;
    SourceLocation entryLocation;
    std::string testName;
    std::vector<AssertionSource> assertions;
    std::vector<ValueType> eventTypes;
    std::vector<ResolvedCall> resolvedCalls;
    std::vector<NativeDependency> nativeModules;
    std::vector<std::size_t> sceneFunctions;
    std::optional<CallScenes> scenePreview;
    bool usesGameRuntime = false;
    bool selectsGameRenderer = false;
    std::optional<GameWindowSettings> gameWindow;
    bool usesSceneStack = false;
    bool usesSceneResults = false;
};

// Identical call text can resolve differently in different scopes. Empty entries are ambiguous.
using ExpressionArgumentHints = std::map<std::string, std::vector<std::string>, std::less<>>;

std::expected<Program, Diagnostic> analyze(std::span<const Document> documents, bool debug = false,
    const RunScenes* scenePreview = nullptr, const SourceLocation* test = nullptr,
    std::vector<Diagnostic>* errors = nullptr, ExpressionArgumentHints* argumentHints = nullptr);
// Returned token views refer to strings in the supplied documents.
std::expected<std::vector<std::string_view>, Diagnostic> references(
    std::span<const Document> documents, const SymbolQuery& query, const SourceLocation* test = nullptr);

} // namespace flow
