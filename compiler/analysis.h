#pragma once

#include "document/document.h"

#include <cstdint>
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
    CollectionCreate, CollectionIndex, CollectionCount, CollectionContainsKey, CollectionPeek, CollectionTake, StandardCall, Outcome
};

struct Expression;

struct Operation {
    Opcode opcode;
    std::vector<Expression> operands;
    std::size_t index = 0;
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
};

struct DebugPoint {
    SourceLocation location;
    std::vector<DebugBinding> bindings;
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

struct Scope {};

struct Statement {
    std::variant<Expression, Store, Branch, Loop, LoopControl, Scope, ReturnValue, Evaluate, CollectionChange, CollectionLoop, RangeLoop> content;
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
};

struct ResolvedCollection {
    CollectionKind kind;
    ValueType item;
    bool operator==(const ResolvedCollection&) const = default;
};

struct Program {
    std::vector<RecordType> records;
    std::vector<Enum> enums;
    std::vector<ResolvedCollection> collections;
    std::vector<Function> functions;
    std::vector<Expression> globals;
    std::vector<ValueType> locals;
    std::vector<Statement> body;
    std::vector<DebugPoint> debugPoints;
    bool profile = false;
};

std::expected<Program, Diagnostic> analyze(std::span<const Document> documents, bool debug = false);

} // namespace flow
