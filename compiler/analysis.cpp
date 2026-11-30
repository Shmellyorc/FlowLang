#include "compiler/expression.h"
#include "document/standard.h"

#include <algorithm>
#include <map>
#include <set>

namespace flow {
namespace {

struct Symbol {
    Address address;
    bool writable = true;
    bool writableFields = true;
};

using Symbols = std::map<std::string, Symbol, std::less<>>;
using Statements = std::vector<Statement>;

std::optional<Opcode> binaryOpcode(std::string_view op)
{
    constexpr std::pair<std::string_view, Opcode> entries[]{
        {"+", Opcode::Add}, {"-", Opcode::Subtract}, {"*", Opcode::Multiply},
        {"/", Opcode::Divide}, {"%", Opcode::Remainder}, {"&&", Opcode::And}, {"||", Opcode::Or},
        {"==", Opcode::Equal}, {"!=", Opcode::NotEqual}, {"<", Opcode::Less},
        {"<=", Opcode::LessEqual}, {">", Opcode::Greater}, {">=", Opcode::GreaterEqual}
    };
    for (const auto& [name, opcode] : entries)
        if (name == op)
            return opcode;
    return std::nullopt;
}

std::string qualified(std::string_view module, std::string_view name)
{
    return module.empty() ? std::string(name) : std::string(module) + "." + std::string(name);
}

std::string staticName(const Syntax& syntax)
{
    if (syntax.kind == SyntaxKind::Name)
        return syntax.text;
    if (syntax.kind == SyntaxKind::Member && syntax.children.front().kind == SyntaxKind::Name)
        return qualified(syntax.children.front().text, syntax.text);
    return {};
}

bool equality(Opcode op)
{
    return op == Opcode::Equal || op == Opcode::NotEqual;
}

Expression operation(ValueType type, Opcode op, std::vector<Expression> operands, std::size_t index = 0)
{
    return {type, Operation{op, std::move(operands), index}};
}

Expression test(Opcode op, Expression left, Expression right)
{
    return operation(Type::Boolean, op, {std::move(left), std::move(right)});
}

bool canCompare(Opcode compare, ValueType type, const Program& program)
{
    return isNumeric(type) || type == Type::Character ||
        (equality(compare) && (type == Type::Boolean || type == Type::String ||
         (type.isRecord() && !program.records[type.index].byValue) || type.isEnum() || type.isCollection()));
}

bool endsWithReturn(const Statements& body)
{
    return std::ranges::any_of(body, [](const Statement& statement) {
        return std::holds_alternative<ReturnValue>(statement.content) ||
            (std::holds_alternative<Scope>(statement.content) && endsWithReturn(statement.children));
    });
}

class Analyzer {
public:
    std::expected<Program, Diagnostic> run(std::span<const Document> documents, bool debug);

private:
    using Value = std::expected<Expression, std::string>;

    struct Definition {
        const Block* block;
        const Document& source;
    };

    struct Frame {
        std::vector<ValueType>& slots;
        std::optional<ValueType> result;
        int loops = 0;

        Variable local(ValueType type)
        {
            const auto index = slots.size();
            slots.push_back(type);
            return {false, index};
        }
    };

    std::expected<ValueType, std::string> resolveType(const DeclaredType& name, bool allowVoid = false, int depth = 0);
    Value collectionCreate(const Syntax& expression, const Symbols& symbols, std::optional<ValueType> expected) const;
    std::expected<CollectionChange, Diagnostic> collectionChange(const CollectionUpdate& block, const Symbols& symbols,
                                                                  const SourceLocation& location) const;
    std::string nameOf(ValueType type) const;
    std::optional<std::size_t> checkpoint(const SourceLocation& location, const Symbols& symbols);
    Value read(std::string_view source, const Symbols& symbols, std::optional<ValueType> expected = {}) const;
    Value resolve(const Syntax& expression, const Symbols& symbols, std::optional<ValueType> expected = {}) const;
    Value call(const Syntax& expression, const Symbols& symbols, std::optional<ValueType> expected,
               std::optional<std::span<const std::string>> actionArguments = {}) const;
    Value binary(Opcode op, const Syntax& left, const Syntax& right, const Symbols& symbols,
                 std::optional<ValueType> expected = {}) const;
    std::expected<std::size_t, std::string> fieldIndex(ValueType type, const std::string& name) const;
    std::expected<Symbol, std::string> address(const Syntax& expression, const Symbols& symbols) const;
    std::expected<Statements, Diagnostic> body(const std::vector<Block>& blocks, const std::string& document,
                                                Symbols symbols, Frame frame);
    std::expected<Statements, Diagnostic> event(const Block& block, const std::string& document,
                                                 Symbols symbols, Frame frame);
    std::expected<Statement, Diagnostic> assignment(const SetVariable& block, const Symbols& symbols,
                                                      SourceLocation location) const;
    std::expected<void, Diagnostic> registerTypes(const std::vector<Definition>& records, const std::vector<Definition>& enums,
                                                  const std::vector<Definition>& routines);
    bool recursiveLayout(std::size_t index, std::vector<int>& states) const;
    std::string visibleName(std::string_view name) const;

    Program program_;
    std::map<std::string, Symbols, std::less<>> globals_;
    std::map<std::string, std::size_t, std::less<>> records_;
    std::map<std::string, std::size_t, std::less<>> enums_;
    std::map<std::pair<std::string, std::string>, std::size_t> routines_;
    std::set<std::string, std::less<>> exports_;
    const Document* current_ = nullptr;
    std::map<FlowBuiltin, ValueType> builtinResults_;
    bool initializingGlobals_ = true;
    bool debug_ = false;
};

std::string Analyzer::visibleName(std::string_view name) const
{
    const auto separator = name.find('.');
    if (separator == name.npos)
        return qualified(current_ ? current_->module : std::string_view{}, name);
    const auto module = name.substr(0, separator);
    if (current_ && (module == current_->module ||
        (importsModule(*current_, module) && exports_.contains(name))))
        return std::string(name);
    return {};
}

std::expected<ValueType, std::string> Analyzer::resolveType(const DeclaredType& name, bool allowVoid, int depth)
{
    if (const auto* builtin = std::get_if<Type>(&name)) {
        if (*builtin < Type::Void || (*builtin == Type::Void && allowVoid))
            return ValueType{*builtin};
        return std::unexpected("This declaration requires a value type.");
    }
    const auto declaration = visibleName(typeName(name));
    if (const auto found = records_.find(declaration); found != records_.end())
        return ValueType::indexed(ValueKind::Record, found->second);
    if (const auto found = enums_.find(declaration); found != enums_.end())
        return ValueType::indexed(ValueKind::Enum, found->second);
    const auto resolveItem = [&](std::string_view item) {
        const auto builtin = builtinType(item);
        return resolveType(builtin ? DeclaredType(*builtin) : DeclaredType(std::string(item)), false, depth + 1);
    };
    if (const auto outcome = outcomeTypeName(typeName(name))) {
        if (depth >= 32)
            return std::unexpected("Value types are nested too deeply.");
        auto value = resolveItem(outcome->value);
        if (!value)
            return value;
        std::vector<ValueType> fields{Type::Boolean, *value};
        std::vector<std::string> names{outcome->error.empty() ? "HasValue" : "IsOk", "Value"};
        std::string label = "Optional<" + nameOf(*value) + ">";
        if (!outcome->error.empty()) {
            auto error = resolveItem(outcome->error);
            if (!error)
                return error;
            fields.push_back(*error);
            names.emplace_back("Error");
            label = "Result<" + nameOf(*value) + ", " + nameOf(*error) + ">";
        }
        const auto found = std::ranges::find_if(program_.records, [&](const RecordType& record) {
            return record.outcome && record.fields == fields;
        });
        if (found != program_.records.end())
            return ValueType::indexed(ValueKind::Record, std::size_t(found - program_.records.begin()));
        const auto index = program_.records.size();
        program_.records.push_back({std::move(label), true, std::move(names), std::move(fields), true});
        return ValueType::indexed(ValueKind::Record, index);
    }
    if (const auto collection = collectionTypeName(typeName(name))) {
        if (depth >= 32)
            return std::unexpected("Collection types are nested too deeply.");
        auto item = resolveItem(collection->element);
        if (!item)
            return item;
        const ResolvedCollection type{collection->kind, *item};
        const auto found = std::ranges::find(program_.collections, type);
        if (found != program_.collections.end())
            return ValueType::indexed(ValueKind::Collection, std::size_t(found - program_.collections.begin()));
        const auto index = program_.collections.size();
        program_.collections.push_back(type);
        return ValueType::indexed(ValueKind::Collection, index);
    }
    return std::unexpected("Unknown type '" + std::string(typeName(name)) + "'.");
}

std::string Analyzer::nameOf(ValueType type) const
{
    if (type.isRecord())
        return program_.records[type.index].name;
    if (type.isEnum())
        return program_.enums[type.index].name;
    if (type.isCollection()) {
        const auto& collection = program_.collections[type.index];
        return std::string(collectionName(collection.kind)) + "<" +
            (collection.kind == CollectionKind::Dictionary ? "string, " : "") + nameOf(collection.item) + ">";
    }
    return std::string(typeName(type.scalar));
}

std::optional<std::size_t> Analyzer::checkpoint(const SourceLocation& location, const Symbols& symbols)
{
    if (!debug_)
        return std::nullopt;
    DebugPoint point{location, {}};
    const auto add = [&](const auto& self, const std::string& name, const Address& address, int depth) -> void {
        point.bindings.push_back({name, nameOf(address.type), address});
        if (!address.type.isRecord() || depth == 2)
            return;
        const auto& record = program_.records[address.type.index];
        for (std::size_t i = 0; i < record.fields.size(); ++i) {
            if (record.outcome && i != 0)
                break;
            auto field = address;
            field.type = record.fields[i];
            field.fields.push_back(i);
            self(self, name + "." + record.names[i], field, depth + 1);
        }
    };
    for (const auto& [name, symbol] : symbols)
        add(add, name, symbol.address, 0);
    const auto index = program_.debugPoints.size();
    program_.debugPoints.push_back(std::move(point));
    return index;
}

Analyzer::Value Analyzer::read(std::string_view source, const Symbols& symbols,
                               std::optional<ValueType> expected) const
{
    const bool acceptsText = expected == ValueType{Type::String};
    const auto first = source.find_first_not_of(" \t\r\n");
    if (acceptsText && first == source.npos)
        return Expression{Type::String, std::string{}};

    auto syntax = parseExpression(source);
    if (!syntax) {
        // A typed text field also accepts prose. Keep syntax diagnostics for explicit
        // literals and expression delimiters, so unfinished calls still fail to build.
        if (acceptsText && source[first] != '\'' && source[first] != '"' && source[first] != '!' &&
            source.find_first_of("()[]<>=*/%&|+\"") == source.npos)
            return Expression{Type::String, std::string(source)};
        return std::unexpected(std::move(syntax.error()));
    }
    if (acceptsText && ((syntax->kind == SyntaxKind::Name && !symbols.contains(syntax->text)) ||
        syntax->numericLiteral() || syntax->kind == SyntaxKind::Boolean))
        return Expression{Type::String, std::string(source)};

    auto result = resolve(*syntax, symbols, expected);
    if (result && expected && result->type != *expected)
        return std::unexpected("Expected " + nameOf(*expected) + " but got " + nameOf(result->type) + ".");
    return result;
}

std::expected<std::size_t, std::string> Analyzer::fieldIndex(ValueType type, const std::string& name) const
{
    if (!type.isRecord())
        return std::unexpected("Type " + nameOf(type) + " has no named fields.");
    const auto& names = program_.records[type.index].names;
    const auto field = std::ranges::find(names, name);
    if (field == names.end())
        return std::unexpected("Unknown field '" + name + "' on " + nameOf(type) + ".");
    return static_cast<std::size_t>(field - names.begin());
}

Analyzer::Value Analyzer::resolve(const Syntax& expression, const Symbols& symbols,
                                  std::optional<ValueType> expected) const
{
    switch (expression.kind) {
    case SyntaxKind::Name: {
        const auto found = symbols.find(expression.text);
        if (found == symbols.end())
            return std::unexpected("Unknown variable '" + expression.text + "'.");
        return Expression{found->second.address.type, found->second.address.variable};
    }
    case SyntaxKind::Prefix: {
        const bool logical = expression.text == "!";
        auto operand = resolve(expression.children.front(), symbols, logical ? ValueType{Type::Boolean} : expected);
        if (!operand)
            return operand;
        if (logical && operand->type == Type::Boolean)
            return operation(Type::Boolean, Opcode::Not, {std::move(*operand)});
        if (!logical && isNumeric(operand->type)) {
            if (expression.text == "+")
                return operand;
            return operation(operand->type, Opcode::Negate, {std::move(*operand)});
        }
        return std::unexpected(logical ? "Logical negation requires bool." : "Unary arithmetic requires a number.");
    }
    case SyntaxKind::Binary:
        return binary(*binaryOpcode(expression.text), expression.children[0], expression.children[1], symbols, expected);
    case SyntaxKind::Member: {
        const auto& prefix = expression.children.front();
        const auto prefixName = staticName(prefix);
        if (!prefixName.empty() && !symbols.contains(prefixName.substr(0, prefixName.find('.')))) {
            if (const auto found = enums_.find(visibleName(prefixName)); found != enums_.end()) {
                const auto& names = program_.enums[found->second].members;
                const auto item = std::ranges::find(names, expression.text);
                if (item == names.end())
                    return std::unexpected("Unknown member '" + expression.text + "' on " + prefixName + ".");
                return Expression{ValueType::indexed(ValueKind::Enum, found->second), std::uint64_t(item - names.begin())};
            }
        }
        auto source = resolve(prefix, symbols);
        if (!source)
            return source;
        if (source->type.isCollection() && expression.text == "Count")
            return operation(Type::Integer, Opcode::CollectionCount, {std::move(*source)});
        auto index = fieldIndex(source->type, expression.text);
        if (!index)
            return std::unexpected(std::move(index.error()));
        const auto type = program_.records[source->type.index].fields[*index];
        return operation(type, Opcode::Member, {std::move(*source)}, *index);
    }
    case SyntaxKind::Index: {
        auto collection = resolve(expression.children[0], symbols);
        if (!collection)
            return collection;
        if (!collection->type.isCollection())
            return std::unexpected("Indexing requires an array, list, or dictionary.");
        const auto& type = program_.collections[collection->type.index];
        if (type.kind == CollectionKind::Stack || type.kind == CollectionKind::Queue)
            return std::unexpected("Use Peek, Pop, or Dequeue to access a stack or queue.");
        const ValueType keyType = type.kind == CollectionKind::Dictionary ? Type::String : Type::Integer;
        auto key = resolve(expression.children[1], symbols, keyType);
        if (!key)
            return key;
        if (key->type != keyType)
            return std::unexpected("The collection index requires " + nameOf(keyType) + ".");
        return operation(type.item, Opcode::CollectionIndex, {std::move(*collection), std::move(*key)});
    }
    case SyntaxKind::Call: return call(expression, symbols, expected);
    default: return readLiteral(expression, expected);
    }
}

Analyzer::Value Analyzer::binary(Opcode op, const Syntax& lhs, const Syntax& rhs, const Symbols& symbols,
                                 std::optional<ValueType> expected) const
{
    const bool logical = op == Opcode::And || op == Opcode::Or;
    const bool comparison = op >= Opcode::Equal && op <= Opcode::GreaterEqual;
    std::optional<ValueType> hint = logical ? std::optional<ValueType>(Type::Boolean)
        : (!comparison && expected && isNumeric(*expected) ? expected : std::nullopt);
    const bool rightFirst = !hint && lhs.numericLiteral() &&
        (!rhs.numericLiteral() || (lhs.kind == SyntaxKind::Integer && rhs.kind == SyntaxKind::Decimal));
    auto first = resolve(rightFirst ? rhs : lhs, symbols, hint);
    if (!first)
        return first;
    auto second = resolve(rightFirst ? lhs : rhs, symbols, first->type);
    if (!second)
        return second;
    if (first->type != second->type)
        return std::unexpected("Operands must have the same type. Got " + nameOf(first->type) +
                               " and " + nameOf(second->type) + ".");
    if (logical && first->type != Type::Boolean)
        return std::unexpected("Boolean operators require bool operands.");
    if (comparison && !canCompare(op, first->type, program_))
        return std::unexpected("This comparison is unavailable for " + nameOf(first->type) + ".");
    if (!logical && !comparison && (!isNumeric(first->type) || (op == Opcode::Remainder && isFloat(first->type))))
        return std::unexpected("This arithmetic operation is unavailable for " + nameOf(first->type) + ".");
    const ValueType type = logical || comparison ? Type::Boolean : first->type;
    if (rightFirst)
        std::swap(first, second);
    return operation(type, op, {std::move(*first), std::move(*second)});
}

Analyzer::Value Analyzer::collectionCreate(const Syntax& expression, const Symbols& symbols,
                                           std::optional<ValueType> expected) const
{
    const auto& name = expression.children.front().text;
    if (!expected || !expected->isCollection())
        return std::unexpected("Give this constructor a declared collection type.");
    const auto type = program_.collections[expected->index];
    if (name != collectionName(type.kind))
        return std::unexpected("The constructor must match the collection type " + nameOf(*expected) + ".");
    const auto count = expression.children.size() - 1;
    if (type.kind == CollectionKind::Dictionary && count % 2 != 0)
        return std::unexpected("Dictionary requires alternating string keys and values.");
    std::vector<Expression> values;
    for (std::size_t i = 0; i < count; ++i) {
        const ValueType slot = type.kind == CollectionKind::Dictionary && i % 2 == 0 ? Type::String : type.item;
        auto value = resolve(expression.children[i + 1], symbols, slot);
        if (!value)
            return value;
        if (value->type != slot)
            return std::unexpected("Collection constructor argument " + std::to_string(i + 1) +
                                   " requires " + nameOf(slot) + ".");
        values.push_back(std::move(*value));
    }
    return operation(*expected, Opcode::CollectionCreate, std::move(values));
}

Analyzer::Value Analyzer::call(const Syntax& expression, const Symbols& symbols,
                               std::optional<ValueType> expected,
                               std::optional<std::span<const std::string>> actionArguments) const
{
    const auto& target = expression.children.front();
    const auto count = actionArguments ? actionArguments->size() : expression.children.size() - 1;
    const auto arguments = [&](std::span<const ValueType> types) -> std::expected<std::vector<Expression>, std::string> {
        if (count != types.size())
            return std::unexpected("Expected " + std::to_string(types.size()) + " arguments.");
        std::vector<Expression> values;
        for (std::size_t i = 0; i < count; ++i) {
            auto argument = actionArguments ? read((*actionArguments)[i], symbols, types[i]) :
                resolve(expression.children[i + 1], symbols, types[i]);
            if (!argument)
                return std::unexpected("Argument " + std::to_string(i + 1) + ". " + argument.error());
            if (argument->type != types[i])
                return std::unexpected("Argument " + std::to_string(i + 1) + " requires " + nameOf(types[i]) + ".");
            values.push_back(std::move(*argument));
        }
        return values;
    };
    if (target.kind == SyntaxKind::Member && target.children.front().kind == SyntaxKind::Name &&
        !symbols.contains(target.children.front().text)) {
        const auto name = target.children.front().text + "." + target.text;
        const auto builtin = std::ranges::find(builtins, name, &Builtin::name);
        if (builtin != std::end(builtins)) {
            std::vector<ValueType> types;
            for (auto parameter : builtin->arguments())
                types.emplace_back(parameter.type);
            auto values = arguments(types);
            if (!values)
                return std::unexpected(std::move(values.error()));
            return operation(builtinResults_.at(builtin->id), Opcode::StandardCall,
                             std::move(*values), builtin->id);
        }
    }
    const auto targetName = staticName(target);
    const bool moduleTarget = target.kind == SyntaxKind::Member && target.children.front().kind == SyntaxKind::Name &&
        !symbols.contains(target.children.front().text) && current_ &&
        (current_->module == target.children.front().text || importsModule(*current_, target.children.front().text));
    if (!actionArguments && (target.kind == SyntaxKind::Name || moduleTarget)) {
        if (const auto record = records_.find(visibleName(targetName)); record != records_.end()) {
            auto values = arguments(program_.records[record->second].fields);
            if (!values)
                return std::unexpected(std::move(values.error()));
            return operation(ValueType::indexed(ValueKind::Record, record->second), Opcode::Construct, std::move(*values), record->second);
        }
    }
    if (!actionArguments && target.kind == SyntaxKind::Name) {
        if (target.text == "Some" || target.text == "None" || target.text == "Ok" || target.text == "Err") {
            if (!expected || !expected->isRecord() || !program_.records[expected->index].outcome)
                return std::unexpected("Give this constructor a declared Optional or Result type.");
            const auto& fields = program_.records[expected->index].fields;
            const bool optional = fields.size() == 2;
            const bool isOptionalConstructor = target.text == "Some" || target.text == "None";
            if (optional != isOptionalConstructor)
                return std::unexpected("Some and None construct Optional. Ok and Err construct Result.");
            const std::size_t index = target.text == "None" ? 0 : target.text == "Err" ? 2 : 1;
            const auto types = index == 0 ? std::span<const ValueType>{} : std::span(fields).subspan(index, 1);
            auto values = arguments(types);
            if (!values)
                return std::unexpected(std::move(values.error()));
            return operation(*expected, Opcode::Outcome, std::move(*values), index);
        }
        if (target.text == "Array" || target.text == "List" || target.text == "Dictionary" ||
            target.text == "Stack" || target.text == "Queue")
            return collectionCreate(expression, symbols, expected);
        if (const auto type = builtinType(target.text); type && isNumeric(*type)) {
            if (count != 1)
                return std::unexpected("Numeric conversion requires one argument.");
            auto operand = resolve(expression.children[1], symbols,
                expression.children[1].numericLiteral() ? std::optional<ValueType>(*type) : std::nullopt);
            if (!operand)
                return operand;
            if (!isNumeric(operand->type) || (isFloat(operand->type) && !isFloat(*type)))
                return std::unexpected("This numeric conversion is unavailable.");
            return operation(*type, Opcode::Convert, {std::move(*operand)});
        }
        if (target.text == "clamp") {
            if (count != 3)
                return std::unexpected("clamp requires a value, a minimum, and a maximum.");
            auto value = resolve(expression.children[1], symbols, expected);
            if (!value)
                return value;
            if (!isNumeric(value->type))
                return std::unexpected("clamp requires numeric arguments.");
            const ValueType type = value->type;
            const ValueType types[]{type, type, type};
            auto values = arguments(types);
            if (!values)
                return std::unexpected(std::move(values.error()));
            return operation(type, Opcode::Clamp, std::move(*values));
        }
    }
    std::string owner;
    std::optional<Expression> receiver;
    if (target.kind == SyntaxKind::Member && !moduleTarget) {
        auto value = resolve(target.children.front(), symbols);
        if (!value)
            return value;
        if (!actionArguments && value->type.isCollection() && target.text == "ContainsKey" &&
            program_.collections[value->type.index].kind == CollectionKind::Dictionary) {
            const ValueType types[]{Type::String};
            auto keys = arguments(types);
            if (!keys)
                return std::unexpected(std::move(keys.error()));
            return operation(Type::Boolean, Opcode::CollectionContainsKey, {std::move(*value), std::move(keys->front())});
        }
        if (!actionArguments && value->type.isCollection()) {
            const auto& type = program_.collections[value->type.index];
            const bool stack = type.kind == CollectionKind::Stack;
            const bool queue = type.kind == CollectionKind::Queue;
            if ((stack || queue) && (target.text == "Peek" || (stack && target.text == "Pop") ||
                                      (queue && target.text == "Dequeue"))) {
                if (count != 0)
                    return std::unexpected("This collection method takes no arguments.");
                return operation(type.item, target.text == "Peek" ? Opcode::CollectionPeek : Opcode::CollectionTake,
                                 {std::move(*value)}, stack);
            }
        }
        if (!value->type.isRecord())
            return std::unexpected("An instance method requires a struct value.");
        owner = nameOf(value->type);
        receiver = std::move(*value);
    } else if (target.kind != SyntaxKind::Name && !moduleTarget) {
        return std::unexpected("Expected a function or instance method name.");
    }
    if (initializingGlobals_)
        return std::unexpected("Global initializers can call constructors and built-in expressions.");
    if (!owner.empty() && owner.find('.') != owner.npos && visibleName(owner).empty())
        return std::unexpected("The receiver type '" + owner + "' is private or its module is unavailable.");
    const auto routine = routines_.find({owner, receiver ? target.text : visibleName(targetName)});
    if (routine == routines_.end())
        return std::unexpected("Unknown or private callable '" + (targetName.empty() ? target.text : targetName) + "'.");
    const auto& signature = program_.functions[routine->second];
    auto values = arguments(std::span(signature.parameters).subspan(receiver.has_value() ? 1 : 0));
    if (!values)
        return std::unexpected(std::move(values.error()));
    if (receiver)
        values->insert(values->begin(), std::move(*receiver));
    return operation(signature.result, Opcode::Call, std::move(*values), routine->second);
}

std::expected<Symbol, std::string> Analyzer::address(const Syntax& expression, const Symbols& symbols) const
{
    if (expression.kind == SyntaxKind::Name) {
        if (const auto found = symbols.find(expression.text); found != symbols.end())
            return found->second;
        return std::unexpected("Unknown variable '" + expression.text + "'.");
    }
    if (expression.kind != SyntaxKind::Member)
        return std::unexpected("Select a variable or one of its fields.");
    auto parent = address(expression.children.front(), symbols);
    if (!parent)
        return parent;
    auto field = fieldIndex(parent->address.type, expression.text);
    if (!field)
        return std::unexpected(std::move(field.error()));
    const auto& record = program_.records[parent->address.type.index];
    parent->address.type = record.fields[*field];
    parent->address.fields.push_back(*field);
    parent->writable = parent->writableFields && !record.outcome;
    parent->writableFields = parent->writable;
    return parent;
}

std::expected<Statement, Diagnostic> Analyzer::assignment(const SetVariable& block, const Symbols& symbols,
                                                          SourceLocation location) const
{
    auto syntax = parseExpression(block.target);
    if (!syntax)
        return std::unexpected(Diagnostic{"FL010", std::move(syntax.error()), location});
    auto target = address(*syntax, symbols);
    if (!target || !target->writable)
        return std::unexpected(Diagnostic{"FL010", target ? "This variable or field is read-only." : target.error(), location});
    const auto type = target->address.type;
    std::optional<Opcode> op;
    std::string_view value = block.value;
    switch (block.operation) {
    case AssignmentOperation::Set: break;
    case AssignmentOperation::Increase: op = Opcode::Add; break;
    case AssignmentOperation::Decrease: op = Opcode::Subtract; break;
    case AssignmentOperation::Multiply: op = Opcode::Multiply; break;
    case AssignmentOperation::Divide: op = Opcode::Divide; break;
    case AssignmentOperation::Toggle:
        if (type != Type::Boolean)
            return std::unexpected(Diagnostic{"FL012", "Toggle requires a bool variable.", location});
        op = Opcode::Not;
        value = "false";
        break;
    case AssignmentOperation::Reset:
        value = defaultValue(type.scalar);
        if (type.kind != ValueKind::Scalar)
            return std::unexpected(Diagnostic{"FL012", "Use Set Variable to assign a value of this type.", location});
        break;
    }
    if (op && *op != Opcode::Not && !isNumeric(type))
        return std::unexpected(Diagnostic{"FL012", "This operation requires a numeric variable.", location});
    auto right = read(value, symbols, type);
    if (!right)
        return std::unexpected(Diagnostic{"FL011", std::move(right.error()), location});
    return Statement{Store{std::move(target->address), std::move(*right), op}, {}};
}

std::expected<CollectionChange, Diagnostic> Analyzer::collectionChange(
    const CollectionUpdate& block, const Symbols& symbols, const SourceLocation& location) const
{
    auto collection = read(block.collection, symbols);
    if (!collection || !collection->type.isCollection())
        return std::unexpected(Diagnostic{"FL021", collection ? "Choose a collection." : collection.error(), location});
    const auto type = program_.collections[collection->type.index];
    if (!supportsCollectionOperation(type.kind, block.operation))
        return std::unexpected(Diagnostic{"FL021", "This operation is unavailable for " + nameOf(collection->type) + ".", location});
    CollectionChange result{block.operation, std::move(*collection), {}, {}};
    if (block.operation == CollectionOperation::Set || block.operation == CollectionOperation::Remove) {
        auto index = read(block.index, symbols, type.kind == CollectionKind::Dictionary ? Type::String : Type::Integer);
        if (!index)
            return std::unexpected(Diagnostic{"FL021", std::move(index.error()), location});
        result.index = std::move(*index);
    }
    if (collectionUsesValue(block.operation)) {
        auto value = read(block.value, symbols, type.item);
        if (!value)
            return std::unexpected(Diagnostic{"FL021", std::move(value.error()), location});
        result.value = std::move(*value);
    }
    return result;
}

std::expected<Statements, Diagnostic> Analyzer::body(const std::vector<Block>& blocks, const std::string& document,
                                                    Symbols symbols, Frame frame)
{
    Statements result;
    std::set<std::string> declared;
    for (std::size_t row = 0; row < blocks.size(); ++row) {
        const auto& block = blocks[row];
        const SourceLocation location{document, block.id};
        if (std::holds_alternative<Comment>(block.content) ||
            (block.disabled && !std::holds_alternative<Compare>(block.content)))
            continue;
        const auto point = isAction(block) ? checkpoint(location, symbols) : std::nullopt;
        if (const auto* local = std::get_if<Local>(&block.content)) {
            const auto& variable = local->declaration;
            if (!validIdentifier(variable.name) || variable.name == "self" || !declared.insert(variable.name).second)
                return std::unexpected(Diagnostic{"FL015", "Enter a distinct local variable name.", location});
            auto type = resolveType(variable.type);
            if (!type)
                return std::unexpected(Diagnostic{"FL015", std::move(type.error()), location});
            auto initial = read(variable.initializer, symbols, *type);
            if (!initial)
                return std::unexpected(Diagnostic{"FL015", std::move(initial.error()), location});
            Address target{frame.local(*type), *type, {}};
            symbols.insert_or_assign(variable.name, Symbol{target});
            result.push_back({Store{target, std::move(*initial), {}}, {}});
        } else if (const auto* print = std::get_if<ConsolePrint>(&block.content)) {
            auto value = read(print->argument, symbols);
            if (!value || value->type == Type::Void)
                return std::unexpected(Diagnostic{"FL009", value ? "Console.Print requires a value." : value.error(), location});
            result.push_back({std::move(*value), {}});
        } else if (const auto* legacy = std::get_if<SetGlobal>(&block.content)) {
            const auto& globals = globals_.at(current_->module);
            const auto global = globals.find(legacy->name);
            if (global == globals.end())
                return std::unexpected(Diagnostic{"FL010", "Unknown global '" + legacy->name + "'.", location});
            auto value = read(legacy->value, symbols, global->second.address.type);
            if (!value)
                return std::unexpected(Diagnostic{"FL011", std::move(value.error()), location});
            result.push_back({Store{global->second.address, std::move(*value), {}}, {}});
        } else if (const auto* update = std::get_if<SetVariable>(&block.content)) {
            auto action = assignment(*update, symbols, location);
            if (!action)
                return std::unexpected(std::move(action.error()));
            result.push_back(std::move(*action));
        } else if (const auto* change = std::get_if<CollectionUpdate>(&block.content)) {
            auto typed = collectionChange(*change, symbols, location);
            if (!typed)
                return std::unexpected(std::move(typed.error()));
            result.push_back({std::move(*typed), {}});
        } else if (const auto* flow = std::get_if<LoopControl>(&block.content)) {
            if (frame.loops == 0)
                return std::unexpected(Diagnostic{"FL016", "Break and Continue must be inside a loop.", location});
            result.push_back({*flow, {}});
        } else if (const auto* invoke = std::get_if<Invoke>(&block.content)) {
            auto target = parseExpression(invoke->target);
            if (!target)
                return std::unexpected(Diagnostic{"FL017", std::move(target.error()), location});
            Syntax callSyntax{SyntaxKind::Call, {}, {std::move(*target)}};
            auto value = call(callSyntax, symbols, {}, std::span(invoke->arguments));
            if (!value)
                return std::unexpected(Diagnostic{"FL017", std::move(value.error()), location});
            const auto* op = std::get_if<Operation>(&value->value);
            if (!op || (op->opcode != Opcode::Call && op->opcode != Opcode::StandardCall))
                return std::unexpected(Diagnostic{"FL017", "Call Action requires a function, method, or built-in.", location});
            if (invoke->destination.empty()) {
                result.push_back({Evaluate{std::move(*value)}, {}});
            } else {
                auto syntax = parseExpression(invoke->destination);
                if (!syntax)
                    return std::unexpected(Diagnostic{"FL017", std::move(syntax.error()), location});
                auto target = address(*syntax, symbols);
                if (!target || !target->writable || target->address.type != value->type || value->type == Type::Void)
                    return std::unexpected(Diagnostic{"FL017", "Choose a writable result variable of type " + nameOf(value->type) + ".", location});
                result.push_back({Store{std::move(target->address), std::move(*value), {}}, {}});
            }
        } else if (const auto* ret = std::get_if<Return>(&block.content)) {
            if (!frame.result)
                return std::unexpected(Diagnostic{"FL018", "Place Return inside a function or method.", location});
            if (*frame.result == Type::Void && ret->value.empty()) {
                result.push_back({ReturnValue{}, {}});
            } else {
                auto value = read(ret->value, symbols, *frame.result);
                if (!value || *frame.result == Type::Void)
                    return std::unexpected(Diagnostic{"FL018", value ? "A void routine returns without a value." : value.error(), location});
                result.push_back({ReturnValue{std::move(*value)}, {}});
            }
        } else {
            auto nested = event(block, document, symbols, frame);
            if (!nested)
                return nested;
            if (std::holds_alternative<Compare>(block.content)) {
                auto* current = &nested->front();
                while (row + 1 < blocks.size()) {
                    const auto& next = blocks[row + 1];
                    const bool final = std::holds_alternative<Else>(next.content);
                    if (!final && !std::holds_alternative<ElseIf>(next.content))
                        break;
                    ++row;
                    auto alternative = event(next, document, symbols, frame);
                    if (!alternative)
                        return alternative;
                    current->otherwise = std::move(*alternative);
                    if (final)
                        break;
                    current = &current->otherwise.front();
                }
            }
            for (auto& item : *nested)
                result.push_back(std::move(item));
        }
        if (point)
            result.back().debugPoint = point;
    }
    return result;
}

std::expected<Statements, Diagnostic> Analyzer::event(const Block& block, const std::string& document,
                                                      Symbols symbols, Frame frame)
{
    if (block.disabled) {
        if (std::holds_alternative<Compare>(block.content) || std::holds_alternative<ElseIf>(block.content))
            return Statements{Statement{Branch{Expression{Type::Boolean, false}}, {}}};
        return Statements{};
    }
    const auto point = checkpoint({document, block.id}, symbols);
    std::vector<Expression> conditions;
    const auto add = [&](const Block& source) -> std::expected<void, Diagnostic> {
        if (source.disabled)
            return {};
        const auto& condition = std::get<Compare>(source.content);
        const SourceLocation location{document, source.id};
        auto left = parseExpression(condition.left);
        auto right = parseExpression(condition.right);
        if (!left || !right)
            return std::unexpected(Diagnostic{"FL013", left ? right.error() : left.error(), location});
        auto expression = binary(comparisonOpcode(condition.operation), *left, *right, symbols);
        if (!expression)
            return std::unexpected(Diagnostic{"FL014", std::move(expression.error()), location});
        if (source.inverted)
            *expression = operation(Type::Boolean, Opcode::Not, {std::move(*expression)});
        if (&source != &block)
            expression->debugPoint = checkpoint(location, symbols);
        conditions.push_back(std::move(*expression));
        return {};
    };
    if (std::holds_alternative<Compare>(block.content))
        if (auto status = add(block); !status)
            return std::unexpected(std::move(status.error()));
    for (const auto& condition : block.conditions)
        if (auto status = add(condition); !status)
            return std::unexpected(std::move(status.error()));

    if (const auto* alternative = std::get_if<ElseIf>(&block.content)) {
        auto test = read(alternative->test, symbols, Type::Boolean);
        if (!test)
            return std::unexpected(Diagnostic{"FL014", std::move(test.error()), {document, block.id}});
        if (block.inverted)
            *test = operation(Type::Boolean, Opcode::Not, {std::move(*test)});
        conditions.insert(conditions.begin(), std::move(*test));
    }
    std::optional<Loop> loop;
    std::optional<CollectionLoop> each;
    std::optional<RangeLoop> range;
    if (const auto* repeat = std::get_if<Repeat>(&block.content)) {
        auto count = read(repeat->count, symbols, Type::Integer);
        if (!count || (!repeat->index.empty() && (!validIdentifier(repeat->index) || repeat->index == "self")))
            return std::unexpected(Diagnostic{"FL016", count ? "Enter a valid loop index name." : count.error(), {document, block.id}});
        const auto counter = frame.local(Type::Integer);
        if (!repeat->index.empty())
            symbols.insert_or_assign(repeat->index, Symbol{{counter, Type::Integer, {}}, false, false});
        loop = Loop{std::move(*count), counter, point};
    } else if (const auto* whileLoop = std::get_if<While>(&block.content)) {
        auto check = read(whileLoop->test, symbols, Type::Boolean);
        if (!check)
            return std::unexpected(Diagnostic{"FL016", std::move(check.error()), {document, block.id}});
        if (block.inverted)
            *check = operation(Type::Boolean, Opcode::Not, {std::move(*check)});
        loop = Loop{std::move(*check), {}, point};
    }
    if (const auto* counted = std::get_if<ForRange>(&block.content)) {
        const SourceLocation location{document, block.id};
        auto first = read(counted->start, symbols, Type::Integer);
        auto last = read(counted->end, symbols, Type::Integer);
        auto step = read(counted->step, symbols, Type::Integer);
        if (!first || !last || !step)
            return std::unexpected(Diagnostic{"FL016", !first ? first.error() : !last ? last.error() : step.error(), location});
        if (!validIdentifier(counted->index) || counted->index == "self")
            return std::unexpected(Diagnostic{"FL016", "Enter a valid For loop index name.", location});
        const auto index = frame.local(Type::Integer);
        symbols.insert_or_assign(counted->index, Symbol{{index, Type::Integer, {}}, false, false});
        range = RangeLoop{std::move(*first), std::move(*last), std::move(*step), index, point};
    }
    if (const auto* foreach = std::get_if<ForEach>(&block.content)) {
        auto input = read(foreach->collection, symbols);
        const SourceLocation location{document, block.id};
        if (!input || !input->type.isCollection())
            return std::unexpected(Diagnostic{"FL021", input ? "For Each requires a collection." : input.error(), location});
        if (!validIdentifier(foreach->item) || foreach->item == "self" ||
            (!foreach->index.empty() && (!validIdentifier(foreach->index) || foreach->index == "self" ||
                                         foreach->item == foreach->index)))
            return std::unexpected(Diagnostic{"FL021", "Enter distinct item and index or key names.", location});
        const auto& type = program_.collections[input->type.index];
        const auto item = frame.local(type.item);
        symbols.insert_or_assign(foreach->item, Symbol{{item, type.item, {}}, false, true});
        std::optional<Variable> index;
        if (!foreach->index.empty()) {
            const ValueType key = type.kind == CollectionKind::Dictionary ? Type::String : Type::Integer;
            index = frame.local(key);
            symbols.insert_or_assign(foreach->index, Symbol{{*index, key, {}}, false, false});
        }
        each = CollectionLoop{std::move(*input), item, index, point};
    }
    if (loop || each || range)
        ++frame.loops;
    auto statements = body(block.children, document, std::move(symbols), frame);
    if (!statements)
        return statements;
    const auto wrap = [&](auto content) {
        Statements next;
        next.push_back({std::move(content), std::move(*statements)});
        *statements = std::move(next);
    };
    if (loop)
        wrap(std::move(*loop));
    else if (each)
        wrap(std::move(*each));
    else if (range)
        wrap(std::move(*range));
    else if (std::holds_alternative<Group>(block.content))
        wrap(Scope{});
    if (!conditions.empty()) {
        auto test = std::move(conditions.front());
        for (std::size_t i = 1; i < conditions.size(); ++i)
            test = operation(Type::Boolean, Opcode::And, {std::move(test), std::move(conditions[i])});
        wrap(Branch{std::move(test)});
    }
    if (point) {
        if (conditions.empty() && !loop && !each && !range && !std::holds_alternative<Group>(block.content))
            wrap(Scope{});
        statements->front().debugPoint = point;
    }
    return statements;
}

bool Analyzer::recursiveLayout(std::size_t index, std::vector<int>& states) const
{
    if (states[index] != 0)
        return states[index] == 1;
    states[index] = 1;
    for (auto field : program_.records[index].fields)
        if (field.isRecord() && program_.records[field.index].byValue && recursiveLayout(field.index, states))
            return true;
    states[index] = 2;
    return false;
}

std::expected<void, Diagnostic> Analyzer::registerTypes(const std::vector<Definition>& records, const std::vector<Definition>& enums,
                                                        const std::vector<Definition>& routines)
{
    for (const auto& definition : records) {
        const auto& record = std::get<Record>(definition.block->content);
        const auto name = qualified(definition.source.module, record.name);
        if (!validIdentifier(record.name) || builtinType(record.name) || record.name == "clamp" || record.name == "Array" || record.name == "List" || record.name == "Dictionary" ||
            record.name == "Stack" || record.name == "Queue" ||
            !records_.emplace(name, program_.records.size()).second)
            return std::unexpected(Diagnostic{"FL019", "Enter a distinct struct type name.", {definition.source.id, definition.block->id}});
        program_.records.push_back({name, record.byValue, {}, {}});
    }
    for (const auto& definition : enums) {
        const auto& declaration = std::get<Enum>(definition.block->content);
        const SourceLocation location{definition.source.id, definition.block->id};
        const auto name = qualified(definition.source.module, declaration.name);
        if (!validIdentifier(declaration.name) || builtinType(declaration.name) || records_.contains(name) ||
            !enums_.emplace(name, program_.enums.size()).second)
            return std::unexpected(Diagnostic{"FL022", "Enter a distinct enum type name.", location});
        std::set<std::string> members;
        if (declaration.members.empty())
            return std::unexpected(Diagnostic{"FL022", "An enum requires at least one member.", location});
        for (const auto& member : declaration.members)
            if (!validIdentifier(member) || !members.insert(member).second)
                return std::unexpected(Diagnostic{"FL022", "Enter distinct enum member names.", location});
        program_.enums.push_back({name, declaration.members});
    }
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& definition = records[i];
        current_ = &definition.source;
        for (const auto& field : std::get<Record>(definition.block->content).fields) {
            auto value = resolveType(field.type);
            auto& type = program_.records[i];
            if (!value || !validIdentifier(field.name) || std::ranges::find(type.names, field.name) != type.names.end())
                return std::unexpected(Diagnostic{"FL019", value ? "Enter distinct field names." : value.error(),
                    {definition.source.id, definition.block->id}});
            type.names.push_back(field.name);
            type.fields.push_back(*value);
        }
    }
    std::vector<int> layouts(program_.records.size());
    for (std::size_t i = 0; i < records.size(); ++i)
        if (recursiveLayout(i, layouts))
            return std::unexpected(Diagnostic{"FL019", "Value struct fields cannot contain a recursive inline layout.",
                {records[i].source.id, records[i].block->id}});
    for (const auto& definition : routines) {
        current_ = &definition.source;
        const auto& routine = std::get<Routine>(definition.block->content);
        const SourceLocation location{definition.source.id, definition.block->id};
        const auto ownerName = routine.owner.empty() ? std::string{} : qualified(current_->module, routine.owner);
        const auto name = routine.owner.empty() ? qualified(current_->module, routine.name) : routine.name;
        if (!validIdentifier(routine.name) ||
            (routine.owner.empty() && (builtinType(routine.name) || records_.contains(name) || enums_.contains(name) || routine.name == "clamp" ||
                                      routine.name == "Array" || routine.name == "List" || routine.name == "Dictionary" ||
                                      routine.name == "Stack" || routine.name == "Queue")) ||
            !routines_.emplace(std::pair{ownerName, name}, program_.functions.size()).second)
            return std::unexpected(Diagnostic{"FL020", "Enter a distinct function or method name.", location});
        Function function;
        function.name = qualified(ownerName, name);
        auto result = resolveType(routine.result, true);
        if (!result)
            return std::unexpected(Diagnostic{"FL020", std::move(result.error()), location});
        function.result = *result;
        if (!routine.owner.empty()) {
            const auto owner = records_.find(ownerName);
            if (owner == records_.end())
                return std::unexpected(Diagnostic{"FL020", "Choose a struct for the method.", location});
            function.parameters.push_back(ValueType::indexed(ValueKind::Record, owner->second));
        }
        std::set<std::string> names{"self"};
        for (const auto& parameter : routine.parameters) {
            auto type = resolveType(parameter.type);
            if (!type || !validIdentifier(parameter.name) || !names.insert(parameter.name).second)
                return std::unexpected(Diagnostic{"FL020", type ? "Enter distinct parameter names." : type.error(), location});
            function.parameters.push_back(*type);
        }
        function.locals = function.parameters;
        program_.functions.push_back(std::move(function));
    }
    return {};
}

std::expected<Program, Diagnostic> Analyzer::run(std::span<const Document> documents, bool debug)
{
    debug_ = debug;
    std::set<std::string_view> ids;
    const Block* start = nullptr;
    const Document* startDocument = nullptr;
    std::set<std::string_view> modules;
    std::vector<Definition> records, enums, routines, globals;
    for (const auto& document : documents) {
        if (auto result = validate(document); !result)
            return std::unexpected(Diagnostic{"FL001", result.error(), {document.id, {}}});
        if (!ids.insert(document.id).second)
            return std::unexpected(Diagnostic{"FL002", "Source documents must have different IDs.", {document.id, {}}});
        if (document.kind == SheetKind::Module &&
            (!validIdentifier(document.module) || !modules.insert(document.module).second ||
            std::ranges::any_of(builtins, [&](const Builtin& builtin) { return builtin.name.starts_with(document.module + "."); })))
            return std::unexpected(Diagnostic{"FL023", "Choose a unique module name distinct from standard library names.", {document.id, {}}});
        globals_.try_emplace(document.module);
        for (const auto& block : document.blocks) {
            if (std::holds_alternative<ApplicationStart>(block.content)) {
                if (start)
                    return std::unexpected(Diagnostic{"FL003", "The project has more than one On Application Start block.", {document.id, block.id}});
                start = &block;
                startDocument = &document;
            } else if (std::holds_alternative<Global>(block.content))
                globals.push_back({&block, document});
            else if (std::holds_alternative<Record>(block.content))
                records.push_back({&block, document});
            else if (std::holds_alternative<Enum>(block.content))
                enums.push_back({&block, document});
            else if (std::holds_alternative<Routine>(block.content))
                routines.push_back({&block, document});
            if (block.exported) {
                if (const auto* routine = std::get_if<Routine>(&block.content))
                    exports_.insert(qualified(document.module, routine->name));
                else if (const auto* record = std::get_if<Record>(&block.content))
                    exports_.insert(qualified(document.module, record->name));
                else if (const auto* enumeration = std::get_if<Enum>(&block.content))
                    exports_.insert(qualified(document.module, enumeration->name));
            }
        }
    }
    if (auto result = registerTypes(records, enums, routines); !result)
        return std::unexpected(std::move(result.error()));
    current_ = nullptr;
    for (const auto& builtin : builtins) {
        const auto type = builtinType(builtin.result);
        builtinResults_.emplace(builtin.id, *resolveType(type ? DeclaredType(*type) : DeclaredType(std::string(builtin.result)), true));
    }
    for (const auto& definition : globals) {
        current_ = &definition.source;
        auto& symbols = globals_.at(current_->module);
        const auto& global = std::get<Global>(definition.block->content);
        const SourceLocation location{definition.source.id, definition.block->id};
        if (!validIdentifier(global.name) || global.name == "self")
            return std::unexpected(Diagnostic{"FL004", "Enter a valid global variable name.", location});
        if (symbols.contains(global.name))
            return std::unexpected(Diagnostic{"FL005", "Global '" + global.name + "' is already declared.", location});
        auto type = resolveType(global.type);
        if (!type)
            return std::unexpected(Diagnostic{"FL007", std::move(type.error()), location});
        auto value = read(global.initializer, symbols, *type);
        if (!value)
            return std::unexpected(Diagnostic{"FL007", std::move(value.error()), location});
        value->debugPoint = checkpoint(location, symbols);
        symbols.emplace(global.name, Symbol{{{true, program_.globals.size()}, *type, {}}});
        program_.globals.push_back(std::move(*value));
    }
    initializingGlobals_ = false;
    for (std::size_t i = 0; i < routines.size(); ++i) {
        const auto& definition = routines[i];
        current_ = &definition.source;
        const auto& routine = std::get<Routine>(definition.block->content);
        auto& function = program_.functions[i];
        Symbols scope = globals_.at(current_->module);
        std::size_t slot = 0;
        if (!routine.owner.empty()) {
            const auto type = function.parameters[slot];
            scope.insert_or_assign("self", Symbol{{{false, slot++}, type, {}}, false, !program_.records[type.index].byValue});
        }
        for (const auto& parameter : routine.parameters) {
            const auto type = function.parameters[slot];
            scope.insert_or_assign(parameter.name, Symbol{{{false, slot++}, type, {}}});
        }
        auto statements = event(*definition.block, current_->id, std::move(scope), {function.locals, function.result});
        if (!statements)
            return std::unexpected(std::move(statements.error()));
        if (function.result != Type::Void && !endsWithReturn(*statements))
            return std::unexpected(Diagnostic{"FL018", "This routine requires a return value on every path.",
                {current_->id, definition.block->id}});
        function.body = std::move(*statements);
    }
    if (!start)
        return std::unexpected(Diagnostic{"FL008", "Add an On Application Start block to the project.", {}});
    current_ = startDocument;
    auto statements = event(*start, current_->id, globals_.at(current_->module), {program_.locals, std::nullopt});
    if (!statements)
        return std::unexpected(std::move(statements.error()));
    program_.body = std::move(*statements);
    return std::move(program_);
}

} // namespace

std::expected<Program, Diagnostic> analyze(std::span<const Document> documents, bool debug)
{
    return Analyzer{}.run(documents, debug);
}

} // namespace flow
