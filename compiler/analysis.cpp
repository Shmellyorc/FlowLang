#include "compiler/expression.h"
#include "compiler/target.h"
#include "document/standard.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace flow {
namespace {

struct Symbol {
    Address address;
    bool writable = true;
    bool writableFields = true;
    const Block* declaration = nullptr;
};

using Symbols = std::map<std::string, Symbol, std::less<>>;
using Statements = std::vector<Statement>;

std::optional<std::size_t> argumentNumber(std::string_view message)
{
    constexpr std::string_view prefix = "Argument ";
    if (!message.starts_with(prefix))
        return std::nullopt;
    message.remove_prefix(prefix.size());
    std::size_t index = 0;
    const auto parsed = std::from_chars(message.data(), message.data() + message.size(), index);
    return parsed.ec == std::errc{} && index ? std::optional(index) : std::nullopt;
}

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


bool equality(Opcode op)
{
    return op == Opcode::Equal || op == Opcode::NotEqual;
}

Expression operation(ValueType type, Opcode op, std::vector<Expression> operands, std::size_t index = 0,
                     std::vector<std::size_t> slots = {})
{
    return {type, Operation{op, std::move(operands), index, std::move(slots)}};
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
            (std::holds_alternative<Scope>(statement.content) && endsWithReturn(statement.children)) ||
            (std::holds_alternative<Branch>(statement.content) && endsWithReturn(statement.children) &&
                endsWithReturn(statement.otherwise));
    });
}

class Analyzer {
public:
    Analyzer() = default;
    Analyzer(std::vector<Diagnostic>* diagnostics, ExpressionArgumentHints* argumentHints)
        : diagnostics_(diagnostics), argumentHints_(argumentHints) {}
    Analyzer(const SymbolQuery& query, std::vector<std::string_view>& tokens) : query_(&query), tokens_(&tokens) {}
    std::expected<Program, Diagnostic> run(std::span<const Document> documents, bool debug, const RunScenes* preview, const SourceLocation* selectedTest = nullptr);

private:
    using Value = std::expected<Expression, std::string>;
    using Defaults = std::vector<std::optional<Expression>>;
    using TypeBindings = std::map<std::string, ValueType, std::less<>>;
    using RoutineName = std::pair<std::string, std::string>;

    struct Definition {
        const Block* block;
        const Document& source;
    };

    struct TypeScope {
        Analyzer& analyzer;
        const Document* previous;
        const TypeBindings* previousTypes;

        TypeScope(Analyzer& owner, const Document& source, const TypeBindings* types)
            : analyzer(owner), previous(owner.current_), previousTypes(owner.activeTypes_)
        {
            owner.current_ = &source;
            owner.activeTypes_ = types;
        }

        ~TypeScope()
        {
            analyzer.current_ = previous;
            analyzer.activeTypes_ = previousTypes;
        }
    };

    struct Frame {
        std::vector<ValueType>& slots;
        std::optional<ValueType> result;
        int loops = 0;
        std::optional<ScenePhase> phase;
        bool application = false;
        std::size_t scene = 0;
        bool cleanup = false;

        Variable local(ValueType type)
        {
            const auto index = slots.size();
            slots.push_back(type);
            return {false, index};
        }
    };

    std::expected<ValueType, std::string> specializeRecord(const std::string& name, std::span<const ValueType> arguments, int depth = 0);
    std::expected<TypeBindings, std::string> bindTypes(const Definition& definition,
        std::span<const TypeParameter> parameters, std::span<const ValueType> arguments);
    std::expected<void, Diagnostic> checkInterfaces();
    std::expected<void, Diagnostic> checkTypeParameters(const Definition& definition, std::span<const TypeParameter> parameters);
    std::expected<std::size_t, std::string> specializeRoutine(const Definition& definition,
        const std::string& owner, std::span<const ValueType> arguments);
    std::expected<void, std::string> specializeMethods(std::size_t index);
    bool inferTypes(std::string_view pattern, ValueType actual, std::span<const TypeParameter> parameters,
        TypeBindings& inferred);
    std::expected<void, Diagnostic> fillFunction(Function& function, const Definition& definition,
        const std::string& ownerName);
    bool nativeTypeSupported(ValueType type, bool result) const;
    std::expected<const Defaults*, Diagnostic> defaultsForRecord(std::size_t index);
    std::expected<void, Diagnostic> compileRoutine(std::size_t index);
    std::expected<ValueType, std::string> resolveType(const DeclaredType& name, bool allowVoid = false, int depth = 0);
    std::expected<TestAssertion, Diagnostic> assertion(const Assertion& entry, const Symbols& symbols,
        const SourceLocation& location);
    std::expected<EventDispatch, Diagnostic> eventAction(const EventAction& action, const Symbols& symbols,
        const SourceLocation& location);
    Value interpolation(const Syntax& expression, const Symbols& symbols);
    std::expected<Statements, Diagnostic> match(const Block& block, const Match& match,
        const std::string& document, const Symbols& symbols, Frame frame);
    Value collectionCreate(const Syntax& expression, const Symbols& symbols, std::optional<ValueType> expected);
    std::expected<CollectionChange, Diagnostic> collectionChange(const CollectionUpdate& block, const Symbols& symbols,
                                                                  const SourceLocation& location);
    std::string nameOf(ValueType type) const;
    std::optional<std::size_t> checkpoint(const SourceLocation& location, const Symbols& symbols);
    Value read(std::string_view source, const Symbols& symbols, std::optional<ValueType> expected = {});
    Value resolve(const Syntax& expression, const Symbols& symbols, std::optional<ValueType> expected = {});
    Value call(const Syntax& expression, const Symbols& symbols, std::optional<ValueType> expected,
               std::optional<std::span<const std::string>> actionArguments = {}, std::span<const std::string> actionNames = {});
    Value binary(Opcode op, const Syntax& left, const Syntax& right, const Symbols& symbols,
                 std::optional<ValueType> expected = {});
    std::expected<std::size_t, std::string> fieldIndex(ValueType type, const std::string& name) const;
    std::expected<Symbol, std::string> address(const Syntax& expression, const Symbols& symbols) const;
    std::expected<Statements, Diagnostic> body(const std::vector<Block>& blocks, const std::string& document,
                                                Symbols symbols, Frame frame, Symbols* resultingScope = nullptr);
    std::expected<Function, Diagnostic> compileScene(const Definition& definition, std::size_t index);
    std::expected<std::vector<Expression>, Diagnostic> sceneArguments(std::size_t index,
        const std::vector<std::string>& input, const Symbols& symbols, const SourceLocation& location);
    std::expected<Statements, Diagnostic> event(const Block& block, const std::string& document,
                                                 Symbols symbols, Frame frame);
    std::expected<Statement, Diagnostic> assignment(const SetVariable& block, const Symbols& symbols,
                                                      SourceLocation location);
    std::expected<void, Diagnostic> registerTypes(const std::vector<Definition>& records, const std::vector<Definition>& enums,
                                                  const std::vector<Definition>& routines);
    bool recursiveLayout(std::size_t index, std::vector<int>& states) const;
    std::expected<Defaults, Diagnostic> compileDefaults(const Definition& definition,
        std::span<const Parameter> parameters, std::span<const ValueType> types);
    std::string visibleName(std::string_view name) const;
    bool visibleOwner(std::string_view name) const;
    void recordReference(const Definition& definition, const Syntax& syntax, std::string_view field = {}) const;
    void recordBinding(const Symbol& symbol, std::string_view name, std::string_view token) const;

    Program program_;
    std::map<std::string, Symbols, std::less<>> globals_;
    std::map<std::string, std::size_t, std::less<>> scenes_;
    struct SceneSignature {
        std::optional<ValueType> result;
        std::span<const Parameter> parameters;
        std::vector<ValueType> types;
        Defaults defaults;
    };
    std::vector<SceneSignature> sceneSignatures_;
    std::optional<ValueType> sceneTimerType_;
    bool runsScenes_ = false;
    std::map<std::string, std::size_t, std::less<>> records_;
    std::map<std::string, std::size_t, std::less<>> enums_;
    std::map<std::pair<std::string, std::string>, std::vector<std::size_t>> routines_;
    std::vector<Routine::Role> routineRoles_;
    std::map<std::size_t, Definition> recordDefinitions_;
    std::map<std::string, Definition, std::less<>> genericRecords_;
    std::map<RoutineName, std::vector<Definition>> genericRoutines_;
    std::map<std::string, std::vector<Definition>, std::less<>> genericMethods_;
    std::map<std::size_t, std::string> checkedMethods_;
    std::set<std::string, std::less<>> nativeSymbols_;
    std::map<std::string, Definition, std::less<>> interfaces_;
    std::map<std::size_t, TypeBindings> recordBindings_;
    std::map<std::size_t, std::vector<ValueType>> recordArguments_;
    std::map<std::size_t, std::string> failedRecords_;
    std::map<std::tuple<std::string, std::string, std::string>, std::size_t> routineInstances_;
    std::set<std::size_t> usedSpecializations_;
    bool probing_ = false;
    ExpressionArgumentHints* argumentHints_ = nullptr;
    std::deque<TypeBindings> routineBindings_;
    const TypeBindings* activeTypes_ = nullptr;
    std::deque<Definition> routineDefinitions_;
    const SymbolQuery* query_ = nullptr;
    std::vector<std::string_view>* tokens_ = nullptr;
    std::set<std::string, std::less<>> exports_;
    const Document* current_ = nullptr;
    std::map<FlowBuiltin, ValueType> builtinResults_;
    std::map<Type, ValueType> checkedTypes_;
    std::map<FlowBuiltin, std::vector<ValueType>> builtinInputs_;
    std::map<FlowBuiltin, Defaults> builtinDefaults_;
    std::map<std::size_t, Defaults> recordDefaults_;
    std::deque<Defaults> routineDefaults_;
    using EventKey = std::variant<std::string, std::pair<std::size_t, std::uint64_t>>;
    std::map<EventKey, ValueType> eventKeyTypes_;
    bool compilingDefaults_ = false;
    bool initializingGlobals_ = true;
    bool debug_ = false;
    std::vector<Diagnostic>* diagnostics_ = nullptr;
};

void Analyzer::recordReference(const Definition& definition, const Syntax& syntax, std::string_view field) const
{
    if (!query_->binding && query_->definition.documentId == definition.source.id && query_->definition.blockId == definition.block->id &&
        (query_->field ? *query_->field == field : field.empty()) && !syntax.token.empty())
        tokens_->push_back(syntax.token);
}

void Analyzer::recordBinding(const Symbol& symbol, std::string_view name, std::string_view token) const
{
    if (query_ && query_->binding && symbol.declaration && !token.empty() &&
        query_->definition.documentId == current_->id && query_->definition.blockId == symbol.declaration->id &&
        (!query_->field || *query_->field == name))
        tokens_->push_back(token);
}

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

bool Analyzer::visibleOwner(std::string_view name) const
{
    if (const auto type = typeApplication(name))
        name = type->name;
    return !name.contains('.') || !visibleName(name).empty();
}

std::expected<ValueType, std::string> Analyzer::resolveType(const DeclaredType& name, bool allowVoid, int depth)
{
    if (const auto* builtin = std::get_if<Type>(&name)) {
        if (*builtin < Type::Void || (*builtin == Type::Void && allowVoid))
            return ValueType{*builtin};
        return std::unexpected("This declaration requires a value type.");
    }
    const auto spelling = trimType(typeName(name));
    if (activeTypes_) {
        const auto bound = activeTypes_->find(spelling);
        if (bound != activeTypes_->end())
            return bound->second;
    }
    const auto declaration = visibleName(spelling);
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
    if (const auto generic = typeApplication(spelling)) {
        std::vector<ValueType> arguments;
        for (const auto argument : generic->arguments) {
            auto type = resolveItem(argument);
            if (!type)
                return type;
            arguments.push_back(*type);
        }
        return specializeRecord(visibleName(generic->name), arguments, depth);
    }
    if (genericRecords_.contains(declaration))
        return std::unexpected("Specify the type arguments for " + declaration + ".");
    if (interfaces_.contains(declaration))
        return std::unexpected("Use " + declaration + " as a type parameter constraint.");
    return std::unexpected("Unknown type '" + std::string(spelling) + "'.");
}

std::expected<Analyzer::TypeBindings, std::string> Analyzer::bindTypes(const Definition& definition,
    std::span<const TypeParameter> parameters, std::span<const ValueType> arguments)
{
    if (parameters.size() != arguments.size())
        return std::unexpected("Expected " + std::to_string(parameters.size()) + " type arguments.");
    TypeScope scope(*this, definition.source, nullptr);
    TypeBindings result;
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        const auto& parameter = parameters[i];
        const auto type = arguments[i];
        if (!parameter.constraint.empty()) {
            const auto contract = visibleName(parameter.constraint);
            if (!interfaces_.contains(contract))
                return std::unexpected("Unknown interface '" + parameter.constraint + "'.");
            bool implemented = false;
            if (type.isRecord()) {
                if (const auto record = recordDefinitions_.find(type.index); record != recordDefinitions_.end()) {
                    TypeScope recordScope(*this, record->second.source, nullptr);
                    for (const auto& claimed : std::get<Record>(record->second.block->content).interfaces)
                        implemented |= visibleName(claimed) == contract;
                }
            }
            if (!implemented)
                return std::unexpected(nameOf(type) + " must implement " + contract + " for " + parameter.name + ".");
        }
        result.emplace(parameter.name, type);
    }
    return result;
}

std::expected<ValueType, std::string> Analyzer::specializeRecord(const std::string& name,
    std::span<const ValueType> arguments, int depth)
{
    const auto definition = genericRecords_.find(name);
    if (definition == genericRecords_.end())
        return std::unexpected("Unknown generic type '" + name + "'.");
    if (depth >= 32)
        return std::unexpected("Generic types are nested too deeply.");
    const auto& record = std::get<Record>(definition->second.block->content);
    auto bindings = bindTypes(definition->second, record.typeParameters, arguments);
    if (!bindings)
        return std::unexpected(bindings.error());
    auto specialization = name + "<";
    for (std::size_t i = 0; i < arguments.size(); ++i)
        specialization += (i ? ", " : "") + nameOf(arguments[i]);
    specialization += ">";
    const auto [entry, inserted] = records_.emplace(specialization, program_.records.size());
    const auto type = ValueType::indexed(ValueKind::Record, entry->second);
    if (!inserted) {
        if (const auto failed = failedRecords_.find(type.index); failed != failedRecords_.end())
            return std::unexpected(failed->second);
        return type;
    }
    recordDefinitions_.emplace(type.index, definition->second);
    recordBindings_.emplace(type.index, std::move(*bindings));
    recordArguments_.emplace(type.index, std::vector<ValueType>(arguments.begin(), arguments.end()));
    auto& resolved = program_.records.emplace_back(RecordType{specialization, record.byValue, {}, {}});
    TypeScope scope(*this, definition->second.source, &recordBindings_.at(type.index));
    for (const auto& field : record.fields) {
        const auto value = resolveType(field.type, false, depth + 1);
        if (!value) {
            const auto message = "In " + specialization + "." + field.name + ". " + value.error();
            failedRecords_.emplace(type.index, message);
            return std::unexpected(message);
        }
        resolved.names.push_back(field.name);
        resolved.fields.push_back(*value);
    }
    return type;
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
    if (!debug_ || (current_ && current_->generatedData))
        return std::nullopt;
    DebugPoint point{location, {}};
    const auto add = [&](const auto& self, const std::string& name, const Address& address, int depth,
                         const std::vector<std::pair<Address, bool>>& guards) -> void {
        point.bindings.push_back({name, nameOf(address.type), address, guards});
        if (!address.type.isRecord() || depth == 2)
            return;
        const auto& record = program_.records[address.type.index];
        for (std::size_t i = 0; i < record.fields.size(); ++i) {
            auto field = address;
            field.type = record.fields[i];
            field.fields.push_back(i);
            auto nestedGuards = guards;
            if (record.outcome && i != 0) {
                auto flag = address;
                flag.type = Type::Boolean;
                flag.fields.push_back(0);
                nestedGuards.emplace_back(std::move(flag), i == 1);
            }
            self(self, name + "." + record.names[i], field, depth + 1, nestedGuards);
        }
    };
    for (const auto& [name, symbol] : symbols)
        add(add, name, symbol.address, 0, {});
    const auto index = program_.debugPoints.size();
    program_.debugPoints.push_back(std::move(point));
    return index;
}

Analyzer::Value Analyzer::read(std::string_view source, const Symbols& symbols,
                               std::optional<ValueType> expected)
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
                                  std::optional<ValueType> expected)
{
    if (!expression.typeArguments.empty())
        return std::unexpected("Type arguments require a call.");
    switch (expression.kind) {
    case SyntaxKind::Name: {
        const auto found = symbols.find(expression.text);
        if (found == symbols.end())
            return std::unexpected("Unknown variable '" + expression.text + "'.");
        recordBinding(found->second, expression.text, expression.token);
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
    case SyntaxKind::Interpolation:
        return interpolation(expression, symbols);
    case SyntaxKind::Binary:
        return binary(*binaryOpcode(expression.text), expression.children[0], expression.children[1], symbols, expected);
    case SyntaxKind::Member: {
        const auto& prefix = expression.children.front();
        const auto prefixName = syntaxName(prefix);
        if (!prefixName.empty() && !symbols.contains(prefixName.substr(0, prefixName.find('.')))) {
            if (const auto found = enums_.find(visibleName(prefixName)); found != enums_.end()) {
                const auto& names = program_.enums[found->second].members;
                const auto item = std::ranges::find(names, expression.text);
                if (item == names.end())
                    return std::unexpected("Unknown member '" + expression.text + "' on " + prefixName + ".");
                return Expression{ValueType::indexed(ValueKind::Enum, found->second),
                    program_.enums[found->second].values[item - names.begin()]};
            }
        }
        auto source = resolve(prefix, symbols);
        if (!source)
            return source;
        if (source->type.isCollection() && expression.text == "Count")
            return operation(Type::Integer, Opcode::CollectionCount, {std::move(*source)});
        if (source->type.isRecord() && !program_.records[source->type.index].outcome) {
            const auto& owner = program_.records[source->type.index].name;
            if (auto methods = specializeMethods(source->type.index); !methods)
                return std::unexpected(std::move(methods.error()));
            const auto found = routines_.find({owner, expression.text});
            if (found != routines_.end() && routineRoles_[found->second.front()] == Routine::Role::Property) {
                const auto index = found->second.front();
                if (initializingGlobals_)
                    return std::unexpected("Computed properties are unavailable during initialization.");
                if (!visibleOwner(owner))
                    return std::unexpected("The property belongs to a private or unavailable type.");
                if (!probing_ && !routineBindings_[index].empty())
                    usedSpecializations_.insert(index);
                if (query_)
                    recordReference(routineDefinitions_[index], expression);
                return operation(program_.functions[index].result, Opcode::Call,
                    {std::move(*source)}, index);
            }
        }
        auto index = fieldIndex(source->type, expression.text);
        if (!index)
            return std::unexpected(std::move(index.error()));
        const auto type = program_.records[source->type.index].fields[*index];
        if (query_ && recordDefinitions_.contains(source->type.index))
            recordReference(recordDefinitions_.at(source->type.index), expression, expression.text);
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

Analyzer::Value Analyzer::interpolation(const Syntax& expression, const Symbols& symbols)
{
    std::vector<Expression> parts;
    for (const auto& fragment : expression.children) {
        auto item = resolve(fragment, symbols);
        if (!item)
            return item;
        const auto type = item->type;
        if (type == Type::String) {
            parts.push_back(std::move(*item));
        } else if (type.isEnum()) {
            parts.push_back(operation(Type::String, Opcode::EnumName, {std::move(*item)}));
        } else if (type == Type::Boolean || type == Type::Character || isNumeric(type)) {
            const auto builtin = type == Type::Boolean ? FLOW_CONVERT_FROM_BOOL : type == Type::Character ?
                FLOW_TEXT_FROM_CHAR : isFloat(type) ? FLOW_CONVERT_FROM_NUMBER :
                isUnsigned(type) ? FLOW_TEXT_FROM_UNSIGNED : FLOW_TEXT_FROM_INTEGER;
            if (type == Type::F32)
                *item = operation(Type::F64, Opcode::Convert, {std::move(*item)});
            else if (integerBits(type) && type != Type::Integer && type != Type::U64)
                *item = operation(isUnsigned(type) ? Type::U64 : Type::Integer, Opcode::Convert, {std::move(*item)});
            parts.push_back(operation(Type::String, Opcode::StandardCall, {std::move(*item)}, builtin));
        } else {
            return std::unexpected("Interpolation requires a string, number, bool, char, or enum.");
        }
    }
    const auto combine = [&](const auto& self, std::span<Expression> items) -> Expression {
        if (items.empty())
            return {Type::String, std::string{}};
        if (items.size() == 1)
            return std::move(items.front());
        const auto middle = items.size() / 2;
        return operation(Type::String, Opcode::StandardCall,
            {self(self, items.first(middle)), self(self, items.subspan(middle))}, FLOW_TEXT_CONCAT);
    };
    return combine(combine, parts);
}

Analyzer::Value Analyzer::binary(Opcode op, const Syntax& lhs, const Syntax& rhs, const Symbols& symbols,
                                 std::optional<ValueType> expected)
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
                                           std::optional<ValueType> expected)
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
                               std::optional<std::span<const std::string>> actionArguments, std::span<const std::string> actionNames)
{
    const auto& target = expression.children.front();
    const auto count = actionArguments ? actionArguments->size() : expression.children.size() - 1;
    if (!actionNames.empty() && actionNames.size() != count)
        return std::unexpected("Call argument names must match the supplied values.");
    const auto labelAt = [&](std::size_t index) -> std::string_view {
        return actionArguments ? actionNames.empty() ? std::string_view{} : std::string_view(actionNames[index]) :
            expression.children[index + 1].argumentName;
    };
    bool named = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (!labelAt(i).empty())
            named = true;
        else if (named)
            return std::unexpected("Argument " + std::to_string(i + 1) + " must be named after a named argument.");
    }
    const auto parameterNames = [](const auto& parameters) {
        std::vector<std::string_view> names;
        names.reserve(parameters.size());
        for (const auto& parameter : parameters)
            names.push_back(parameter.name);
        return names;
    };
    const auto recordNames = [&](std::span<const std::string_view> names) {
        if (!argumentHints_ || actionArguments || probing_ || expression.token.empty() || !count || names.empty())
            return;
        std::vector<std::string> labels;
        labels.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
            labels.emplace_back(labelAt(i).empty() ? names[i] : labelAt(i));
        const auto [entry, inserted] = argumentHints_->try_emplace(std::string(expression.token), labels);
        if (!inserted && entry->second != labels)
            entry->second.clear();
    };
    const auto bind = [&](std::size_t size, std::span<const std::string_view> names)
        -> std::expected<std::vector<std::size_t>, std::string> {
        std::vector<std::size_t> slots;
        slots.reserve(size);
        for (std::size_t i = 0; i < count; ++i) {
            const auto label = labelAt(i);
            auto slot = i;
            if (!label.empty()) {
                if (names.empty())
                    return std::unexpected("This call does not accept named arguments.");
                const auto found = std::ranges::find(names, label);
                if (found == names.end())
                    return std::unexpected("Argument " + std::to_string(i + 1) + " names an unknown parameter '" + std::string(label) + "'.");
                slot = static_cast<std::size_t>(found - names.begin());
                if (std::ranges::find(slots, slot) != slots.end())
                    return std::unexpected("Argument " + std::to_string(i + 1) + " supplies '" + std::string(label) + "' more than once.");
            } else if (slot >= size) {
                return std::unexpected("Expected " + std::to_string(size) + " arguments.");
            }
            slots.push_back(slot);
        }
        return slots;
    };
    std::vector<std::size_t> argumentSlots;
    const auto arguments = [&](std::span<const ValueType> types, std::span<const std::optional<Expression>> defaults = {},
                               bool builtin = false, std::span<const std::string_view> names = {})
        -> std::expected<std::vector<Expression>, std::string> {
        if (!named && (count > types.size() || (count < types.size() && (defaults.empty() || (compilingDefaults_ && !builtin)))))
            return std::unexpected("Expected " + std::to_string(types.size()) + " arguments.");
        auto slots = bind(types.size(), names);
        if (!slots)
            return std::unexpected(std::move(slots.error()));
        std::vector<bool> supplied(types.size());
        std::vector<Expression> values;
        for (std::size_t i = 0; i < count; ++i) {
            const auto slot = (*slots)[i];
            supplied[slot] = true;
            auto argument = actionArguments ? read((*actionArguments)[i], symbols, types[slot]) :
                resolve(expression.children[i + 1], symbols, types[slot]);
            const auto detail = "Argument " + std::to_string(i + 1) +
                (labelAt(i).empty() ? "" : " ('" + std::string(labelAt(i)) + "')");
            if (!argument)
                return std::unexpected(detail + ". " + argument.error());
            if (argument->type != types[slot])
                return std::unexpected(detail + " requires " + nameOf(types[slot]) + ".");
            values.push_back(std::move(*argument));
        }
        for (std::size_t i = 0; i < types.size(); ++i) {
            if (supplied[i])
                continue;
            if (i >= defaults.size() || !defaults[i] || (compilingDefaults_ && !builtin)) {
                const auto missing = named && i < names.size() ? "'" + std::string(names[i]) + "'" : std::to_string(i + 1);
                return std::unexpected("Missing required argument " + missing + ".");
            }
            values.push_back(*defaults[i]);
            slots->push_back(i);
        }
        argumentSlots = named && !std::ranges::is_sorted(*slots) ? std::move(*slots) : std::vector<std::size_t>{};
        return values;
    };
    if (target.kind == SyntaxKind::Member && target.text == "TryParse" &&
        syntaxName(target.children.front()) == "Enum" && !symbols.contains("Enum")) {
        if (target.typeArguments.size() != 1)
            return std::unexpected("Use Enum.TryParse<EnumType>(name).");
        const auto enumType = resolveType(std::string(target.typeArguments.front()));
        if (!enumType || !enumType->isEnum())
            return std::unexpected("Enum.TryParse requires a visible enum type.");
        const auto optional = resolveType("Optional<" + std::string(target.typeArguments.front()) + ">");
        if (!optional)
            return std::unexpected(optional.error());
        const ValueType inputs[]{Type::String};
        auto values = arguments(inputs);
        if (!values)
            return std::unexpected(values.error());
        const std::string_view names[]{"name"};
        recordNames(names);
        return operation(*optional, Opcode::EnumParse, std::move(*values), enumType->index);
    }
    if (!actionArguments && target.kind == SyntaxKind::Member &&
        syntaxName(target.children.front()) == "TryConvert" && !symbols.contains("TryConvert")) {
        if (!target.typeArguments.empty())
            return std::unexpected("TryConvert does not accept type arguments.");
        const auto type = builtinType(target.text);
        if (!type || !isNumeric(*type) || count != 1)
            return std::unexpected("Choose a numeric type and one argument for TryConvert.");
        if (named)
            return std::unexpected("TryConvert takes a positional value.");
        const auto& syntax = expression.children[1];
        auto operand = resolve(syntax, symbols);
        if (!operand && syntax.kind == SyntaxKind::Integer && !syntax.text.starts_with('-'))
            operand = resolve(syntax, symbols, Type::U64);
        if (!operand)
            return operand;
        if (!isNumeric(operand->type))
            return std::unexpected("TryConvert requires a numeric argument.");
        const std::string_view names[]{"number"};
        recordNames(names);
        return operation(checkedTypes_.at(*type), Opcode::CheckedConvert, {std::move(*operand)});
    }
    if (target.kind == SyntaxKind::Member && target.children.front().kind == SyntaxKind::Name &&
        !symbols.contains(target.children.front().text)) {
        const auto name = target.children.front().text + "." + target.text;
        const auto builtin = std::ranges::find(builtins, name, &Builtin::name);
        if (builtin != std::end(builtins)) {
            if (!target.typeArguments.empty())
                return std::unexpected("This standard library call does not accept type arguments.");
            const auto defaults = builtinDefaults_.find(builtin->id);
            const auto names = parameterNames(builtin->arguments());
            auto values = arguments(builtinInputs_.at(builtin->id),
                defaults == builtinDefaults_.end() ? std::span<const std::optional<Expression>>{} :
                    std::span<const std::optional<Expression>>(defaults->second), true, names);
            if (!values)
                return std::unexpected(std::move(values.error()));
            recordNames(names);
            program_.usesGameRuntime |= isGameBuiltin(builtin->id);
            program_.selectsGameRenderer |= builtin->id == FLOW_GAME_SET_RENDERER;
            return operation(builtinResults_.at(builtin->id), Opcode::StandardCall,
                             std::move(*values), builtin->id, std::move(argumentSlots));
        }
    }
    const auto targetName = syntaxName(target);
    const bool moduleTarget = target.kind == SyntaxKind::Member && target.children.front().kind == SyntaxKind::Name &&
        !symbols.contains(target.children.front().text) && current_ &&
        (current_->module == target.children.front().text || importsModule(*current_, target.children.front().text));
    if (!actionArguments && (target.kind == SyntaxKind::Name || moduleTarget)) {
        const auto visible = visibleName(targetName);
        std::optional<std::size_t> index;
        if (const auto record = records_.find(visible); record != records_.end()) {
            if (!target.typeArguments.empty())
                return std::unexpected("This type has no type parameters.");
            index = record->second;
        } else if (genericRecords_.contains(visible)) {
            if (!target.typeArguments.empty()) {
                std::vector<ValueType> types;
                for (const auto item : target.typeArguments) {
                    auto type = resolveType(builtinType(item) ? DeclaredType(*builtinType(item)) : DeclaredType(std::string(item)));
                    if (!type)
                        return std::unexpected(type.error());
                    types.push_back(*type);
                }
                const auto type = specializeRecord(visible, types);
                if (!type)
                    return std::unexpected(type.error());
                index = type->index;
            } else if (expected && expected->isRecord() && program_.records[expected->index].name.starts_with(visible + "<")) {
                index = expected->index;
            } else {
                return std::unexpected("Specify the constructor's type arguments or declare its result type.");
            }
        }
        if (index) {
            std::span<const std::optional<Expression>> defaults;
            if (!compilingDefaults_) {
                const auto resolved = defaultsForRecord(*index);
                if (!resolved)
                    return std::unexpected(resolved.error().message);
                defaults = **resolved;
            }
            const auto& fields = program_.records[*index];
            const std::vector<std::string_view> names(fields.names.begin(), fields.names.end());
            auto values = arguments(fields.fields, defaults, false, names);
            if (!values)
                return std::unexpected(std::move(values.error()));
            recordNames(names);
            return operation(ValueType::indexed(ValueKind::Record, *index), Opcode::Construct, std::move(*values), *index, std::move(argumentSlots));
        }
    }
    if (!actionArguments && target.kind == SyntaxKind::Name) {
        const bool builtinConstructor = target.text == "Array" || target.text == "List" || target.text == "Dictionary" ||
            target.text == "Stack" || target.text == "Queue" || target.text == "Some" || target.text == "None" ||
            target.text == "Ok" || target.text == "Err" || target.text == "clamp" || builtinType(target.text).has_value();
        if (builtinConstructor && !target.typeArguments.empty())
            return std::unexpected("This built-in expression does not accept type arguments.");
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
            target.text == "Stack" || target.text == "Queue") {
            if (named)
                return std::unexpected("Collection constructors take positional values.");
            return collectionCreate(expression, symbols, expected);
        }
        if (const auto type = builtinType(target.text); type && isNumeric(*type)) {
            if (count != 1 || named)
                return std::unexpected("Numeric conversion requires one positional argument.");
            auto operand = resolve(expression.children[1], symbols,
                expression.children[1].numericLiteral() ? std::optional<ValueType>(*type) : std::nullopt);
            if (!operand)
                return operand;
            if (!isNumeric(operand->type) || (isFloat(operand->type) && !isFloat(*type)))
                return std::unexpected("This numeric conversion is unavailable.");
            return operation(*type, Opcode::Convert, {std::move(*operand)});
        }
        if (target.text == "clamp") {
            if (count != 3 || named)
                return std::unexpected("clamp requires a value, a minimum, and a maximum in positional order.");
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
            const std::string_view names[]{"value", "minimum", "maximum"};
            recordNames(names);
            return operation(type, Opcode::Clamp, std::move(*values));
        }
    }
    std::string owner;
    std::optional<Expression> receiver;
    bool constructor = false;
    if (target.kind == SyntaxKind::Member && !moduleTarget) {
        const auto prefix = syntaxName(target.children.front());
        const auto root = prefix.substr(0, prefix.find('.'));
        if (!prefix.empty() && !symbols.contains(root)) {
            const auto qualifiedOwner = visibleName(prefix);
            const auto found = routines_.find({qualifiedOwner, target.text});
            if (records_.contains(qualifiedOwner) && found != routines_.end() &&
                routineRoles_[found->second.front()] == Routine::Role::Constructor) {
                owner = qualifiedOwner;
                constructor = true;
            }
        }
    }
    if (target.kind == SyntaxKind::Member && !moduleTarget && !constructor) {
        auto value = resolve(target.children.front(), symbols);
        if (!value)
            return value;
        if (!actionArguments && value->type.isCollection() && target.text == "ContainsKey" &&
            program_.collections[value->type.index].kind == CollectionKind::Dictionary) {
            const ValueType types[]{Type::String};
            auto keys = arguments(types);
            if (!keys)
                return std::unexpected(std::move(keys.error()));
            const std::string_view names[]{"key"};
            recordNames(names);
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
        if (auto methods = specializeMethods(value->type.index); !methods)
            return std::unexpected(std::move(methods.error()));
        receiver = std::move(*value);
    } else if (target.kind != SyntaxKind::Name && !moduleTarget && !constructor) {
        return std::unexpected("Expected a function or instance method name.");
    }
    if (initializingGlobals_ || compilingDefaults_)
        return std::unexpected("Initializers can call constructors and built-in expressions.");
    if (!owner.empty() && !visibleOwner(owner))
        return std::unexpected("The receiver type '" + owner + "' is private or its module is unavailable.");
    const RoutineName key{owner, owner.empty() ? visibleName(targetName) : target.text};
    const auto group = routines_.find(key);
    const auto generic = genericRoutines_.find(key);
    std::vector<std::size_t> candidates;
    if (group != routines_.end() && target.typeArguments.empty()) {
        const auto role = routineRoles_[group->second.front()];
        if (role == Routine::Role::Property)
            return std::unexpected("Read a property without parentheses.");
        if (role == Routine::Role::Constructor && !constructor)
            return std::unexpected("Call the constructor on the struct type.");
        candidates = group->second;
    }
    if (candidates.empty() && generic == genericRoutines_.end())
        return std::unexpected("Unknown or private callable '" + (targetName.empty() ? target.text : targetName) + "'.");
    const auto available = [&](std::size_t index) {
        const auto& definition = routineDefinitions_[index];
        return !owner.empty() || definition.source.module == current_->module || definition.block->exported;
    };
    const auto typed = [&](std::size_t index) {
        const auto& routine = std::get<Routine>(routineDefinitions_[index].block->content);
        const auto names = parameterNames(routine.parameters);
        return arguments(std::span(program_.functions[index].parameters).subspan(receiver ? 1 : 0),
            routineDefaults_[index], false, names);
    };
    const auto finish = [&](std::size_t index, std::vector<Expression> values) -> Value {
        if (argumentHints_ && !actionArguments && !probing_) {
            const auto& routine = std::get<Routine>(routineDefinitions_[index].block->content);
            recordNames(parameterNames(routine.parameters));
        }
        if (query_) {
            const auto& definition = routineDefinitions_[index];
            recordReference(definition, target);
            if (query_->binding && query_->field && query_->definition.documentId == definition.source.id &&
                query_->definition.blockId == definition.block->id)
                for (std::size_t i = 0; i < count; ++i)
                    if (labelAt(i) == *query_->field)
                        tokens_->push_back(labelAt(i));
        }
        if (!probing_ && !routineBindings_[index].empty())
            usedSpecializations_.insert(index);
        if (receiver) {
            values.insert(values.begin(), std::move(*receiver));
            if (!argumentSlots.empty()) {
                for (auto& slot : argumentSlots)
                    ++slot;
                argumentSlots.insert(argumentSlots.begin(), 0);
            }
        }
        return operation(program_.functions[index].result, Opcode::Call, std::move(values), index, std::move(argumentSlots));
    };
    if (generic == genericRoutines_.end() && candidates.size() == 1 && available(candidates.front())) {
        const auto index = candidates.front();
        auto values = typed(index);
        return values ? finish(index, std::move(*values)) : std::unexpected(std::move(values.error()));
    }

    std::vector<std::optional<ValueType>> inferred;
    const auto tokenCount = tokens_ ? tokens_->size() : 0;
    const auto outerProbe = probing_;
    probing_ = true;
    for (std::size_t i = 0; i < count; ++i) {
        const auto value = actionArguments ? read((*actionArguments)[i], symbols) : resolve(expression.children[i + 1], symbols);
        inferred.push_back(value ? std::optional(value->type) : std::nullopt);
    }
    if (tokens_)
        tokens_->resize(tokenCount);
    probing_ = outerProbe;
    std::string genericError;
    if (generic != genericRoutines_.end()) {
        std::vector<ValueType> explicitTypes;
        for (const auto name : target.typeArguments) {
            auto type = resolveType(builtinType(name) ? DeclaredType(*builtinType(name)) : DeclaredType(std::string(name)));
            if (!type)
                return std::unexpected(type.error());
            explicitTypes.push_back(*type);
        }
        for (const auto& definition : generic->second) {
            if (owner.empty() && definition.source.module != current_->module && !definition.block->exported)
                continue;
            const auto& declaration = std::get<Routine>(definition.block->content);
            auto types = explicitTypes;
            const auto names = parameterNames(declaration.parameters);
            auto slots = bind(declaration.parameters.size(), names);
            if (!slots) {
                genericError = slots.error();
                continue;
            }
            if (types.empty()) {
                TypeBindings bindings;
                bool compatible = count <= declaration.parameters.size();
                {
                    const auto boundOwner = records_.find(owner);
                    const auto bound = boundOwner == records_.end() ? recordBindings_.end() : recordBindings_.find(boundOwner->second);
                    TypeScope scope(*this, definition.source, bound == recordBindings_.end() ? nullptr : &bound->second);
                    for (std::size_t i = 0; compatible && i < count; ++i)
                        if (inferred[i])
                            compatible = inferTypes(typeName(declaration.parameters[(*slots)[i]].type), *inferred[i], declaration.typeParameters, bindings);
                }
                if (!compatible)
                    continue;
                for (const auto& parameter : declaration.typeParameters) {
                    const auto bound = bindings.find(parameter.name);
                    if (bound != bindings.end())
                        types.push_back(bound->second);
                }
                if (types.size() != declaration.typeParameters.size()) {
                    genericError = "Could not infer every type argument for '" + targetName + "'. Specify them explicitly.";
                    continue;
                }
            }
            const auto selected = specializeRoutine(definition, owner, types);
            if (!selected)
                genericError = selected.error();
            else
                candidates.push_back(*selected);
        }
    }
    std::optional<std::size_t> best;
    int highest = -1;
    bool tied = false;
    std::vector<std::pair<std::size_t, std::string>> rejections;
    for (const auto index : candidates) {
        if (!available(index))
            continue;
        probing_ = true;
        const auto values = typed(index);
        probing_ = outerProbe;
        if (tokens_)
            tokens_->resize(tokenCount);
        if (!values) {
            if (rejections.size() < 8)
                rejections.emplace_back(index, values.error());
            continue;
        }
        int score = (values->size() == count ? 2 : 0) + routineBindings_[index].empty();
        for (std::size_t i = 0; i < count; ++i)
            if (inferred[i] == (*values)[i].type)
                score += 4;
        if (score > highest) {
            best = index;
            highest = score;
            tied = false;
        } else if (score == highest) {
            tied = true;
        }
    }
    if (!best) {
        if (rejections.empty() && !genericError.empty())
            return std::unexpected(genericError);
        const auto argument = rejections.empty() ? std::nullopt : argumentNumber(rejections.front().second);
        const bool sameArgument = argument && std::ranges::all_of(rejections, [&](const auto& rejected) {
            return argumentNumber(rejected.second) == argument;
        });
        auto message = sameArgument ? "Argument " + std::to_string(*argument) + " does not match the reported overloads of '" + targetName + "'." :
            "No visible overload of '" + targetName + "' accepts these arguments.";
        for (const auto& [index, error] : rejections) {
            const auto& function = program_.functions[index];
            message += "\n" + targetName + "(";
            const auto parameters = std::span(function.parameters).subspan(receiver ? 1 : 0);
            for (std::size_t i = 0; i < parameters.size(); ++i)
                message += (i ? ", " : "") + nameOf(parameters[i]);
            message += "): " + error;
        }
        return std::unexpected(std::move(message));
    }
    if (tied)
        return std::unexpected("Ambiguous overload of '" + targetName + "'. Give the arguments an explicit type.");
    auto values = typed(*best);
    return values ? finish(*best, std::move(*values)) : std::unexpected(values.error());
}

std::expected<Symbol, std::string> Analyzer::address(const Syntax& expression, const Symbols& symbols) const
{
    if (expression.kind == SyntaxKind::Name) {
        if (const auto found = symbols.find(expression.text); found != symbols.end()) {
            recordBinding(found->second, expression.text, expression.token);
            return found->second;
        }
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
    if (query_ && recordDefinitions_.contains(parent->address.type.index))
        recordReference(recordDefinitions_.at(parent->address.type.index), expression, expression.text);
    parent->address.type = record.fields[*field];
    parent->address.fields.push_back(*field);
    parent->writable = parent->writableFields && !record.outcome;
    parent->writableFields = parent->writable;
    return parent;
}

std::expected<EventDispatch, Diagnostic> Analyzer::eventAction(const EventAction& action, const Symbols& symbols,
    const SourceLocation& location)
{
    const auto fail = [&](std::string message, std::optional<std::string> expression = {}) {
        return std::unexpected(Diagnostic{"FL027", std::move(message), location, std::move(expression)});
    };
    auto key = read(action.key, symbols);
    if (!key && validIdentifier(action.key) && !symbols.contains(action.key))
        key = Expression{Type::String, action.key};
    if (!key)
        return fail(key.error(), action.key);
    if (key->type != Type::String && !key->type.isEnum())
        return fail("Use a string or enum value as the event key.", action.key);

    EventDispatch result{action.operation, std::move(*key), 0, {}, {}};
    ValueType payloadType = Type::Void;
    if (action.operation == EventOperation::Emit) {
        if (!action.argument.empty()) {
            auto payload = read(action.argument, symbols);
            if (!payload || payload->type == Type::Void)
                return fail(payload ? "Emit requires a value for the payload." : payload.error(), action.argument);
            payloadType = payload->type;
            result.payload = std::move(*payload);
        }
    } else if (action.operation == EventOperation::Subscribe || !action.argument.empty()) {
        const auto syntax = parseExpression(action.argument);
        const auto name = syntax ? syntaxName(*syntax) : std::string{};
        const auto found = name.empty() ? routines_.end() : routines_.find({{}, visibleName(name)});
        if (found == routines_.end())
            return fail("Choose a visible named function as the handler.", action.argument);
        std::vector<std::size_t> handlers;
        for (const auto index : found->second) {
            const auto& declaration = routineDefinitions_[index];
            if (declaration.source.module == current_->module || declaration.block->exported)
                handlers.push_back(index);
        }
        if (handlers.size() != 1)
            return fail("Choose an unambiguous visible handler or call the overload from a wrapper.", action.argument);
        const auto index = handlers.front();
        const auto& handler = program_.functions[index];
        if (handler.result != Type::Void || handler.parameters.size() > 1)
            return fail("An event handler must return void and accept zero or one parameter.");
        if (query_)
            recordReference(routineDefinitions_[index], *syntax);
        result.function = index;
        if (!handler.parameters.empty())
            payloadType = handler.parameters.front();
    }
    if (action.operation != EventOperation::Unsubscribe) {
        std::optional<EventKey> literal;
        if (const auto* name = std::get_if<std::string>(&result.key.value))
            literal = *name;
        else if (const auto* value = std::get_if<std::uint64_t>(&result.key.value); result.key.type.isEnum() && value)
            literal = std::pair{result.key.type.index, *value};
        if (literal) {
            const auto [found, inserted] = eventKeyTypes_.emplace(*literal, payloadType);
            if (!inserted && found->second != payloadType)
                return fail("This event key already uses payload type " + nameOf(found->second) +
                    ". This block uses " + nameOf(payloadType) + ".", action.argument);
        }
    }
    const auto signature = std::ranges::find(program_.eventTypes, payloadType);
    result.signature = signature - program_.eventTypes.begin();
    if (signature == program_.eventTypes.end())
        program_.eventTypes.push_back(payloadType);
    return result;
}

std::expected<Statement, Diagnostic> Analyzer::assignment(const SetVariable& block, const Symbols& symbols,
                                                          SourceLocation location)
{
    auto syntax = parseExpression(block.target);
    if (!syntax)
        return std::unexpected(Diagnostic{"FL010", std::move(syntax.error()), location, block.target});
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
        return std::unexpected(Diagnostic{"FL011", std::move(right.error()), location, block.value});
    return Statement{Store{std::move(target->address), std::move(*right), op}, {}};
}

std::expected<CollectionChange, Diagnostic> Analyzer::collectionChange(
    const CollectionUpdate& block, const Symbols& symbols, const SourceLocation& location)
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
                                                    Symbols symbols, Frame frame, Symbols* resultingScope)
{
    Statements result;
    std::set<std::string> declared;
    for (std::size_t row = 0; row < blocks.size(); ++row) {
        const auto& block = blocks[row];
        const SourceLocation location{document, block.id};
        if (std::holds_alternative<Comment>(block.content) ||
            (block.disabled && !startsBranch(block)))
            continue;
        const auto point = isAction(block) ? checkpoint(location, symbols) : std::nullopt;
        if (point && frame.cleanup)
            program_.debugPoints[*point].detail = "Running deferred cleanup";
        if (const auto* run = std::get_if<RunScenes>(&block.content)) {
            if (!frame.application)
                return std::unexpected(Diagnostic{"FL031", "Run Scenes belongs in On Application Start.", location});
            const auto start = scenes_.find(run->initial);
            if (start == scenes_.end())
                return std::unexpected(Diagnostic{"FL031", "Choose an existing starting scene.", location});
            auto arguments = sceneArguments(start->second, run->arguments, symbols, location);
            if (!arguments)
                return std::unexpected(std::move(arguments.error()));
            runsScenes_ = true;
            result.push_back({CallScenes{start->second, std::move(*arguments)}, {}, {}, point});
        } else if (std::holds_alternative<GoToScene>(block.content) || std::holds_alternative<StopScenes>(block.content) ||
                   std::holds_alternative<PopScene>(block.content)) {
            if (!frame.phase || (*frame.phase != ScenePhase::Enter && *frame.phase != ScenePhase::Update))
                return std::unexpected(Diagnostic{"FL031", "Change scenes from On Enter or On Update.", location});
            ChangeScene change{std::holds_alternative<PopScene>(block.content) ? popScene : stopSceneStack};
            if (const auto* move = std::get_if<GoToScene>(&block.content)) {
                const auto destination = scenes_.find(move->target);
                if (destination == scenes_.end())
                    return std::unexpected(Diagnostic{"FL031", "Unknown scene '" + move->target + "'.", location});
                change.request = static_cast<std::int32_t>(destination->second) + (move->push ? pushSceneOffset : 0);
                program_.usesSceneStack |= move->push;
                const auto resultType = sceneSignatures_[destination->second].result;
                if (!move->push && sceneSignatures_[frame.scene].result && sceneSignatures_[frame.scene].result != resultType)
                    return std::unexpected(Diagnostic{"FL031", "A scene that returns a value can only be replaced by a scene with the same result type.", location});
                if (!move->destination.empty()) {
                    const auto target = symbols.find(move->destination);
                    if (!move->push || !resultType || target == symbols.end() || !target->second.writable ||
                        target->second.address.type != *resultType)
                        return std::unexpected(Diagnostic{"FL031", resultType ?
                            "Store the scene result in a writable " + nameOf(*resultType) + " variable." :
                            "Choose a scene that returns a value before assigning a result.", location});
                    recordBinding(target->second, move->destination, move->destination);
                    change.destination = target->second.address;
                }
                auto arguments = sceneArguments(destination->second, move->arguments, symbols, location);
                if (!arguments)
                    return std::unexpected(std::move(arguments.error()));
                change.arguments = std::move(*arguments);
            } else if (const auto* pop = std::get_if<PopScene>(&block.content); pop && !pop->value.empty()) {
                const auto optional = sceneSignatures_[frame.scene].result;
                if (!optional)
                    return std::unexpected(Diagnostic{"FL031", "Set a result type on the scene before returning a value.", location});
                auto value = read(pop->value, symbols, program_.records[optional->index].fields[1]);
                if (!value)
                    return std::unexpected(Diagnostic{"FL031", std::move(value.error()), location, pop->value});
                change.returned = operation(*optional, Opcode::Outcome, {std::move(*value)}, 1);
            }
            result.push_back({std::move(change), {}, {}, point});
        } else if (std::holds_alternative<SceneTimer>(block.content) || std::holds_alternative<CancelSceneTimer>(block.content)) {
            const auto* timer = std::get_if<SceneTimer>(&block.content);
            const auto& name = timer ? timer->name : std::get<CancelSceneTimer>(block.content).name;
            const auto target = symbols.find(name);
            if (!frame.phase || !sceneTimerType_ || target == symbols.end() || target->second.address.type != *sceneTimerType_)
                return std::unexpected(Diagnostic{"FL032", "Choose a timer declared by Start Scene Timer in this scene.", location});
            SetSceneTimer action{target->second.address};
            if (timer) {
                auto duration = read(timer->seconds, symbols, Type::F64);
                if (!duration)
                    return std::unexpected(Diagnostic{"FL032", std::move(duration.error()), location, timer->seconds});
                action.seconds = std::move(*duration);
                action.repeat = timer->repeat;
            }
            result.push_back({std::move(action), {}, {}, point});
        } else if (const auto* local = std::get_if<Local>(&block.content)) {
            const auto& variable = local->declaration;
            if (!validIdentifier(variable.name) || variable.name == "self" || !declared.insert(variable.name).second)
                return std::unexpected(Diagnostic{"FL015", "Enter a distinct local variable name.", location});
            auto type = resolveType(variable.type);
            if (!type)
                return std::unexpected(Diagnostic{"FL015", std::move(type.error()), location});
            auto initial = read(variable.initializer, symbols, *type);
            if (!initial)
                return std::unexpected(Diagnostic{"FL015", std::move(initial.error()), location, variable.initializer});
            Address target{frame.local(*type), *type, {}};
            symbols.insert_or_assign(variable.name, Symbol{target, !variable.constant, !variable.constant, &block});
            result.push_back({Store{target, std::move(*initial), {}}, {}});
        } else if (const auto* assertionBlock = std::get_if<Assertion>(&block.content)) {
            auto compiled = assertion(*assertionBlock, symbols, location);
            if (!compiled)
                return std::unexpected(std::move(compiled.error()));
            result.push_back({std::move(*compiled), {}});
        } else if (const auto* print = std::get_if<ConsolePrint>(&block.content)) {
            auto value = read(print->argument, symbols);
            if (!value || value->type == Type::Void)
                return std::unexpected(Diagnostic{"FL009", value ? "Console.Print requires a value." : value.error(), location, print->argument});
            result.push_back({std::move(*value), {}});
        } else if (const auto* legacy = std::get_if<SetGlobal>(&block.content)) {
            const auto& globals = globals_.at(current_->module);
            const auto global = globals.find(legacy->name);
            if (global == globals.end())
                return std::unexpected(Diagnostic{"FL010", "Unknown global '" + legacy->name + "'.", location});
            if (!global->second.writable)
                return std::unexpected(Diagnostic{"FL010", "This constant cannot be assigned.", location});
            auto value = read(legacy->value, symbols, global->second.address.type);
            if (!value)
                return std::unexpected(Diagnostic{"FL011", std::move(value.error()), location, legacy->value});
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
        } else if (const auto* action = std::get_if<EventAction>(&block.content)) {
            auto dispatch = eventAction(*action, symbols, location);
            if (!dispatch)
                return std::unexpected(std::move(dispatch.error()));
            result.push_back({std::move(*dispatch), {}});
        } else if (const auto* invoke = std::get_if<Invoke>(&block.content)) {
            auto target = parseExpression(invoke->target);
            if (!target)
                return std::unexpected(Diagnostic{"FL017", std::move(target.error()), location});
            Syntax callSyntax{SyntaxKind::Call, {}, {std::move(*target)}};
            auto value = call(callSyntax, symbols, {}, std::span(invoke->arguments), invoke->argumentNames);
            if (!value) {
                Diagnostic error{"FL017", std::move(value.error()), location};
                if (const auto index = argumentNumber(error.message); index && *index <= invoke->arguments.size()) {
                    error.argument = *index - 1;
                    error.expression = invoke->arguments[*error.argument];
                }
                return std::unexpected(std::move(error));
            }
            const auto* op = std::get_if<Operation>(&value->value);
            if (!op || (op->opcode != Opcode::Call && op->opcode != Opcode::StandardCall))
                return std::unexpected(Diagnostic{"FL017", "Call Action requires a function, method, or built-in.", location});
            if (op->opcode == Opcode::Call) {
                const auto& callee = program_.functions[op->index];
                const auto& signature = std::get<Routine>(routineDefinitions_[op->index].block->content);
                ResolvedCall resolved{location, callee.location, signature.parameters, Type::Void, callee.name};
                const auto declared = [&](ValueType type) -> DeclaredType {
                    return type.kind == ValueKind::Scalar ? DeclaredType(type.scalar) : DeclaredType(nameOf(type));
                };
                resolved.result = declared(callee.result);
                const auto types = std::span(callee.parameters).last(resolved.parameters.size());
                for (std::size_t i = 0; i < resolved.parameters.size(); ++i)
                    resolved.parameters[i].type = declared(types[i]);
                program_.resolvedCalls.push_back(std::move(resolved));
            }
            if (invoke->declareResult) {
                if (value->type == Type::Void)
                    return std::unexpected(Diagnostic{"FL017", "This call does not return a value.", location});
                const auto& name = invoke->destination;
                if (!validIdentifier(name) || name == "self" || !declared.insert(name).second)
                    return std::unexpected(Diagnostic{"FL017", "Enter a distinct local variable name for the call result.", location});
                Address destination{frame.local(value->type), value->type, {}};
                symbols.insert_or_assign(name, Symbol{destination, true, true, &block});
                result.push_back({Store{destination, std::move(*value), {}}, {}});
            } else if (invoke->destination.empty()) {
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
        } else if (const auto* unwrap = std::get_if<Unwrap>(&block.content)) {
            const auto fail = [&](std::string message) {
                return std::unexpected(Diagnostic{"FL043", std::move(message), location, unwrap->value});
            };
            if (!frame.result || !frame.result->isRecord() || !program_.records[frame.result->index].outcome)
                return fail("Unwrap or Return requires a function that returns Result or Optional.");
            auto value = read(unwrap->value, symbols);
            if (!value)
                return fail(std::move(value.error()));
            const auto type = value->type;
            if (!type.isRecord() || !program_.records[type.index].outcome)
                return fail("Choose a Result or Optional expression.");
            const auto& input = program_.records[type.index].fields;
            const auto& output = program_.records[frame.result->index].fields;
            if (input.size() != output.size() || (input.size() == 3 && input[2] != output[2]))
                return fail("The expression and function must both return Optional or use the same Result error type.");
            if (!validIdentifier(unwrap->name) || unwrap->name == "self" || !declared.insert(unwrap->name).second)
                return std::unexpected(Diagnostic{"FL043", "Enter a distinct local name for the unwrapped value.", location});
            const auto subject = frame.local(type);
            const auto member = [&](std::size_t index) {
                return operation(input[index], Opcode::Member, {Expression{type, subject}}, index);
            };
            result.push_back({Store{{subject, type, {}}, std::move(*value), {}}, {}, {}, point});
            std::vector<Expression> error;
            if (input.size() == 3)
                error.push_back(member(2));
            const bool optional = error.empty();
            auto early = checkpoint(location, symbols);
            if (early) {
                auto& debug = program_.debugPoints[*early];
                debug.detail = optional ? "Returning None" : "Returning error";
                debug.breakable = false;
                if (!optional)
                    debug.bindings.push_back({"Returning error", nameOf(input[2]), {subject, input[2], {2}}, {}});
            }
            auto outcome = operation(*frame.result, Opcode::Outcome, std::move(error), optional ? 0 : 2);
            result.push_back({Branch{operation(Type::Boolean, Opcode::Not, {member(0)})},
                {{ReturnValue{std::move(outcome)}, {}, {}, early}}});
            Address destination{frame.local(input[1]), input[1], {}};
            symbols.insert_or_assign(unwrap->name, Symbol{destination, true, true, &block});
            result.push_back({Store{destination, member(1), {}}, {}});
            continue;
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
            if (startsBranch(block)) {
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
    if (resultingScope)
        *resultingScope = std::move(symbols);
    return result;
}

std::expected<Statements, Diagnostic> Analyzer::match(const Block& block, const Match& match,
    const std::string& document, const Symbols& symbols, Frame frame)
{
    auto value = read(match.subject, symbols);
    const SourceLocation location{document, block.id};
    const auto fail = [&](std::string message, const SourceLocation& at) {
        return std::unexpected(Diagnostic{"FL026", std::move(message), at});
    };
    if (!value)
        return fail(value.error(), location);
    const auto type = value->type;
    const bool outcome = type.isRecord() && program_.records[type.index].outcome;
    const bool open = type == Type::String || isNumeric(type);
    if (!open && !outcome && !type.isEnum())
        return fail("Match requires a string, number, enum, Optional, or Result.", location);
    const auto fields = outcome ? program_.records[type.index].fields : std::vector<ValueType>{};
    const bool optional = outcome && fields.size() == 2;
    const auto patterns = outcome ? (optional ? std::vector<std::string>{"Some", "None"} :
        std::vector<std::string>{"Ok", "Err"}) : type.isEnum() ? program_.enums[type.index].members : std::vector<std::string>{};
    const auto subject = frame.local(type);
    Statement scope{Scope{}, {{Store{{subject, type, {}}, std::move(*value), {}}, {}}}};
    scope.debugPoint = checkpoint(location, symbols);
    std::vector<Statement> cases;
    std::set<std::size_t> seen;
    std::set<std::variant<std::string, std::uint64_t, double>> literalCases;
    bool fallback = false;
    for (const auto& arm : block.children) {
        const auto& pattern = std::get<MatchArm>(arm.content);
        const SourceLocation armLocation{document, arm.id};
        const bool wildcard = pattern.pattern == "_";
        auto member = std::string_view(pattern.pattern);
        if (type.isEnum()) {
            if (const auto separator = member.rfind('.'); separator != member.npos &&
                visibleName(member.substr(0, separator)) == nameOf(type))
                member.remove_prefix(separator + 1);
        }
        const auto index = std::ranges::find(patterns, member) - patterns.begin();
        if (fallback || (wildcard && !open && seen.size() == patterns.size()))
            return fail("This case is unreachable.", armLocation);
        std::optional<Expression> literal;
        if (!wildcard && open) {
            const auto syntax = parseExpression(member);
            if (!syntax || (type == Type::String ? syntax->kind != SyntaxKind::String : !syntax->numericLiteral()))
                return fail(type == Type::String ? "Enter a quoted string for this case." : "Enter a numeric literal for this case.", armLocation);
            auto parsed = readLiteral(*syntax, type);
            if (!parsed || parsed->type != type)
                return fail(parsed ? "The case type must match the subject." : parsed.error(), armLocation);
            const auto inserted = type == Type::String ?
                literalCases.insert(std::get<std::string>(parsed->value)).second : isFloat(type) ?
                literalCases.insert(std::get<double>(parsed->value)).second :
                literalCases.insert(std::get<std::uint64_t>(parsed->value)).second;
            if (!inserted)
                return fail("This case duplicates a previous value.", armLocation);
            literal = std::move(*parsed);
        } else if (!wildcard && (static_cast<std::size_t>(index) == patterns.size() || !seen.insert(index).second)) {
            return fail("Choose an unused case for " + nameOf(type) + ".", armLocation);
        }
        fallback = wildcard;
        const std::size_t payload = wildcard || !outcome ? 0 : index == 0 ? 1 : optional ? 0 : 2;
        auto visible = symbols;
        Statements statements;
        if (!pattern.binding.empty()) {
            if (!payload || !validIdentifier(pattern.binding) || pattern.binding == "self")
                return fail("Choose a valid binding name for a case with a payload.", armLocation);
            const auto payloadType = fields[payload];
            const Address target{frame.local(payloadType), payloadType, {}};
            visible.insert_or_assign(pattern.binding, Symbol{target, false, false});
            statements.push_back({Store{target, operation(payloadType, Opcode::Member,
                {Expression{type, subject}}, payload), {}}, {}});
        }
        auto body = this->body(arm.children, document, visible, frame);
        if (!body)
            return body;
        Statement selected{Scope{}, std::move(*body)};
        selected.debugPoint = checkpoint(armLocation, visible);
        statements.push_back(std::move(selected));
        if (wildcard || (!open && seen.size() == patterns.size())) {
            cases.push_back({Scope{}, std::move(statements)});
        } else {
            Expression test = outcome ?
                operation(Type::Boolean, Opcode::Member, {Expression{type, subject}}) :
                operation(Type::Boolean, Opcode::Equal,
                    {Expression{type, subject}, open ? std::move(*literal) :
                        Expression{type, program_.enums[type.index].values[index]}});
            if (outcome && index == 1)
                test = operation(Type::Boolean, Opcode::Not, {std::move(test)});
            cases.push_back({Branch{std::move(test)}, std::move(statements)});
        }
    }
    if (!open && !fallback && seen.size() != patterns.size()) {
        std::string missing;
        for (std::size_t index = 0; index < patterns.size(); ++index)
            if (!seen.contains(index))
                missing += (missing.empty() ? "" : ", ") + patterns[index];
        return fail("Match is missing cases for " + missing + ".", location);
    }
    for (std::size_t size = cases.size(); size > 1; --size)
        cases[size - 2].otherwise.push_back(std::move(cases[size - 1]));
    if (!cases.empty())
        scope.children.push_back(std::move(cases.front()));
    return Statements{std::move(scope)};
}

std::expected<TestAssertion, Diagnostic> Analyzer::assertion(const Assertion& entry, const Symbols& symbols,
    const SourceLocation& location)
{
    const auto fail = [&](std::string message, const std::string& expression) {
        return std::unexpected(Diagnostic{"FL040", std::move(message), location, expression});
    };
    using enum AssertionKind;
    const bool boolean = entry.kind == True || entry.kind == False;
    const bool compare = entry.kind == Equal || entry.kind == Near;
    auto actual = read(entry.actual, symbols, boolean ? std::optional<ValueType>(Type::Boolean) : std::nullopt);
    if (!actual)
        return fail(std::move(actual.error()), entry.actual);
    std::optional<Expression> expected, tolerance;
    if (compare) {
        if (entry.kind == Near && !isFloat(actual->type))
            return fail("Assert Near requires f32 or f64 values.", entry.actual);
        if (!canCompare(Opcode::Equal, actual->type, program_))
            return fail("Assert Equal cannot compare " + nameOf(actual->type) + ".", entry.actual);
        auto value = read(entry.expected, symbols, actual->type);
        if (!value)
            return fail(std::move(value.error()), entry.expected);
        expected = std::move(*value);
        if (entry.kind == Near) {
            auto value = read(entry.tolerance, symbols, actual->type);
            if (!value)
                return fail(std::move(value.error()), entry.tolerance);
            tolerance = std::move(*value);
        }
    } else if (!boolean) {
        const bool optional = entry.kind == HasValue || entry.kind == IsNone;
        if (!actual->type.isRecord() || !program_.records[actual->type.index].outcome ||
            program_.records[actual->type.index].fields.size() != (optional ? 2 : 3))
            return fail(optional ? "This assertion requires an Optional value." : "This assertion requires a Result value.", entry.actual);
    }
    const auto index = program_.assertions.size();
    program_.assertions.push_back({location, std::string(assertionName(entry.kind))});
    return TestAssertion{entry.kind, std::move(*actual), std::move(expected), std::move(tolerance), index};
}

std::expected<Statements, Diagnostic> Analyzer::event(const Block& block, const std::string& document,
                                                      Symbols symbols, Frame frame)
{
    if (block.disabled) {
        if (startsBranch(block) || std::holds_alternative<ElseIf>(block.content))
            return Statements{Statement{Branch{Expression{Type::Boolean, false}}, {}}};
        return Statements{};
    }
    if (const auto* value = std::get_if<Match>(&block.content))
        return match(block, *value, document, symbols, frame);
    const auto point = checkpoint({document, block.id}, symbols);
    if (std::holds_alternative<Defer>(block.content)) {
        auto cleanup = body(block.children, document, std::move(symbols),
            {frame.slots, std::nullopt, 0, {}, false, 0, true});
        if (!cleanup)
            return cleanup;
        return Statements{Statement{Defer{}, std::move(*cleanup), {}, point}};
    }
    std::vector<Expression> conditions;
    const auto add = [&](const Block& source) -> std::expected<void, Diagnostic> {
        if (source.disabled)
            return {};
        const auto& condition = std::get<Compare>(source.content);
        const SourceLocation location{document, source.id};
        auto left = parseExpression(condition.left);
        auto right = parseExpression(condition.right);
        if (!left || !right)
            return std::unexpected(Diagnostic{"FL013", left ? right.error() : left.error(), location, left ? condition.right : condition.left});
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

    const auto* condition = std::get_if<If>(&block.content);
    const auto* alternative = std::get_if<ElseIf>(&block.content);
    if (condition || alternative) {
        const auto& expression = condition ? condition->test : alternative->test;
        auto test = read(expression, symbols, Type::Boolean);
        if (!test)
            return std::unexpected(Diagnostic{"FL014", std::move(test.error()), {document, block.id}, expression});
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
            return std::unexpected(Diagnostic{"FL016", std::move(check.error()), {document, block.id}, whileLoop->test});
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
            return std::unexpected(Diagnostic{"FL016", !first ? first.error() : !last ? last.error() : step.error(), location, !first ? counted->start : !last ? counted->end : counted->step});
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

std::expected<Analyzer::Defaults, Diagnostic> Analyzer::compileDefaults(const Definition& definition,
    std::span<const Parameter> parameters, std::span<const ValueType> types)
{
    Defaults defaults;
    const SourceLocation location{definition.source.id, definition.block->id};
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        const auto& parameter = parameters[i];
        if (parameter.initializer) {
            auto value = read(*parameter.initializer, {}, types[i]);
            if (!value)
                return std::unexpected(Diagnostic{"FL024", "Default for '" + parameter.name + "'. " + value.error(), location});
            defaults.emplace_back(std::move(*value));
        } else {
            defaults.emplace_back();
        }
    }
    return defaults;
}

bool Analyzer::inferTypes(std::string_view pattern, ValueType actual,
    std::span<const TypeParameter> parameters, TypeBindings& inferred)
{
    pattern = trimType(pattern);
    if (std::ranges::find(parameters, pattern, &TypeParameter::name) != parameters.end()) {
        const auto [found, inserted] = inferred.emplace(pattern, actual);
        return inserted || found->second == actual;
    }
    if (const auto shape = collectionTypeName(pattern))
        return actual.isCollection() && program_.collections[actual.index].kind == shape->kind &&
            inferTypes(shape->element, program_.collections[actual.index].item, parameters, inferred);
    if (const auto shape = outcomeTypeName(pattern)) {
        if (!actual.isRecord() || !program_.records[actual.index].outcome)
            return false;
        const auto& fields = program_.records[actual.index].fields;
        return fields.size() == (shape->error.empty() ? 2 : 3) && inferTypes(shape->value, fields[1], parameters, inferred) &&
            (shape->error.empty() || inferTypes(shape->error, fields[2], parameters, inferred));
    }
    if (const auto shape = typeApplication(pattern)) {
        if (!actual.isRecord() || !program_.records[actual.index].name.starts_with(visibleName(shape->name) + "<"))
            return false;
        const auto values = recordArguments_.find(actual.index);
        if (values == recordArguments_.end() || shape->arguments.size() != values->second.size())
            return false;
        for (std::size_t i = 0; i < shape->arguments.size(); ++i)
            if (!inferTypes(shape->arguments[i], values->second[i], parameters, inferred))
                return false;
        return true;
    }
    const auto scalar = builtinType(pattern);
    const auto type = resolveType(scalar ? DeclaredType(*scalar) : DeclaredType(std::string(pattern)));
    // Argument validation handles coercible literals for the portions that contain no type parameter.
    return type.has_value();
}

std::expected<const Analyzer::Defaults*, Diagnostic> Analyzer::defaultsForRecord(std::size_t index)
{
    if (const auto found = recordDefaults_.find(index); found != recordDefaults_.end())
        return &found->second;
    const auto& definition = recordDefinitions_.at(index);
    const auto context = recordBindings_.find(index);
    TypeScope scope(*this, definition.source, context == recordBindings_.end() ? nullptr : &context->second);
    const auto& fields = std::get<Record>(definition.block->content).fields;
    const auto previous = std::exchange(compilingDefaults_, true);
    auto defaults = compileDefaults(definition, fields, program_.records[index].fields);
    compilingDefaults_ = previous;
    if (!defaults)
        return std::unexpected(defaults.error());
    return &recordDefaults_.emplace(index, std::move(*defaults)).first->second;
}

std::expected<std::size_t, std::string> Analyzer::specializeRoutine(const Definition& definition,
    const std::string& owner, std::span<const ValueType> arguments)
{
    const auto& declaration = std::get<Routine>(definition.block->content);
    auto bindings = bindTypes(definition, declaration.typeParameters, arguments);
    if (!bindings)
        return std::unexpected(bindings.error());
    if (const auto ownerRecord = records_.find(owner); ownerRecord != records_.end())
        if (const auto ownerBindings = recordBindings_.find(ownerRecord->second); ownerBindings != recordBindings_.end())
            bindings->insert(ownerBindings->second.begin(), ownerBindings->second.end());
    const auto base = owner.empty() ? qualified(definition.source.module, declaration.name) : qualified(owner, declaration.name);
    auto name = base;
    if (!arguments.empty()) {
        name += "<";
        for (std::size_t i = 0; i < arguments.size(); ++i)
            name += (i ? ", " : "") + nameOf(arguments[i]);
        name += ">";
    }
    const auto key = std::tuple{definition.source.id, definition.block->id, name};
    if (const auto existing = routineInstances_.find(key); existing != routineInstances_.end())
        return existing->second;
    if (routineInstances_.size() >= 512)
        return std::unexpected("Generic routine specialization exceeded the project limit.");
    TypeScope scope(*this, definition.source, &*bindings);
    Function function;
    function.name = name;
    if (const auto ready = fillFunction(function, definition, owner); !ready)
        return std::unexpected(ready.error().message);
    const auto previous = std::exchange(compilingDefaults_, true);
    auto defaults = compileDefaults(definition, declaration.parameters,
        std::span(function.parameters).last(declaration.parameters.size()));
    compilingDefaults_ = previous;
    if (!defaults)
        return std::unexpected(defaults.error().message);
    const auto index = program_.functions.size();
    program_.functions.push_back(std::move(function));
    routineDefinitions_.push_back(definition);
    routineRoles_.push_back(declaration.role);
    routineBindings_.push_back(std::move(*bindings));
    routineDefaults_.push_back(std::move(*defaults));
    routineInstances_.emplace(key, index);
    return index;
}

std::expected<void, std::string> Analyzer::specializeMethods(std::size_t index)
{
    if (!recordBindings_.contains(index))
        return {};
    auto [check, first] = checkedMethods_.try_emplace(index);
    if (!first) {
        if (!check->second.empty())
            return std::unexpected(check->second);
        return {};
    }
    const auto& owner = program_.records[index].name;
    const auto base = typeApplication(owner);
    const auto methods = base ? genericMethods_.find(base->name) : genericMethods_.end();
    if (methods == genericMethods_.end())
        return {};
    for (const auto& method : methods->second) {
        const auto& routine = std::get<Routine>(method.block->content);
        const RoutineName key{owner, routine.name};
        if (!routine.typeParameters.empty()) {
            genericRoutines_[key].push_back(method);
            continue;
        }
        const auto specialized = specializeRoutine(method, owner, {});
        if (!specialized) {
            check->second = specialized.error();
            return std::unexpected(check->second);
        }
        auto& group = routines_[key];
        if (std::ranges::any_of(group, [&](std::size_t previous) {
                return routineRoles_[previous] != routine.role || routine.role == Routine::Role::Property ||
                    program_.functions[previous].parameters == program_.functions[*specialized].parameters;
            })) {
            check->second = "Overloads on " + owner + "." + routine.name + " need distinct parameter types and the same callable kind.";
            return std::unexpected(check->second);
        }
        group.push_back(*specialized);
    }
    return {};
}

bool Analyzer::nativeTypeSupported(ValueType type, bool result) const
{
    if (type.isEnum()) {
        return std::ranges::all_of(program_.enums[type.index].values, [](std::uint64_t value) {
            return std::in_range<std::int32_t>(std::bit_cast<std::int64_t>(value));
        });
    }
    if (type.isRecord()) {
        const auto& record = program_.records[type.index];
        return record.byValue && !record.outcome && !record.fields.empty() &&
            std::ranges::all_of(record.fields, [](ValueType field) {
                return isNumeric(field) || field == Type::Character;
            });
    }
    return isNumeric(type) || type == Type::Boolean || type == Type::Character ||
        (result ? type == Type::Void : type == Type::String);
}

std::expected<void, Diagnostic> Analyzer::fillFunction(Function& function, const Definition& definition,
    const std::string& ownerName)
{
    const auto& routine = std::get<Routine>(definition.block->content);
    const SourceLocation location{definition.source.id, definition.block->id};
    function.location = location;
    auto result = resolveType(routine.result, true);
    if (!result)
        return std::unexpected(Diagnostic{"FL020", std::move(result.error()), location});
    function.result = *result;
    if (!routine.owner.empty()) {
        const auto owner = records_.find(ownerName);
        if (owner == records_.end())
            return std::unexpected(Diagnostic{"FL020", "Choose a struct for the method.", location});
        const auto type = ValueType::indexed(ValueKind::Record, owner->second);
        if (routine.role == Routine::Role::Constructor && function.result != type)
            return std::unexpected(Diagnostic{"FL020", "A constructor returns its owning struct.", location});
        if (routine.role == Routine::Role::Property && (function.result == Type::Void || !routine.parameters.empty() ||
            std::ranges::find(program_.records[type.index].names, routine.name) != program_.records[type.index].names.end()))
            return std::unexpected(Diagnostic{"FL020", "A property requires a distinct name, a value type, and no parameters.", location});
        if (routine.role != Routine::Role::Constructor)
            function.parameters.push_back(type);
    } else if (routine.role != Routine::Role::Ordinary) {
        return std::unexpected(Diagnostic{"FL020", "Choose an owning struct.", location});
    }
    std::set<std::string> names{"self"};
    for (const auto& parameter : routine.parameters) {
        auto type = resolveType(parameter.type);
        if (!type || !validIdentifier(parameter.name) || !names.insert(parameter.name).second)
            return std::unexpected(Diagnostic{"FL020", type ? "Enter distinct parameter names." : type.error(), location});
        function.parameters.push_back(*type);
    }
    function.locals = function.parameters;
    return {};
}

std::expected<void, Diagnostic> Analyzer::registerTypes(const std::vector<Definition>& records, const std::vector<Definition>& enums,
                                                        const std::vector<Definition>& routines)
{
    for (const auto& definition : records) {
        const auto& record = std::get<Record>(definition.block->content);
        const auto name = qualified(definition.source.module, record.name);
        if (!validIdentifier(record.name) || builtinType(record.name) || record.name == "clamp" || record.name == "Array" || record.name == "List" || record.name == "Dictionary" ||
            record.name == "Stack" || record.name == "Queue" ||
            genericRecords_.contains(name) || !records_.emplace(name, program_.records.size()).second)
            return std::unexpected(Diagnostic{"FL019", "Enter a distinct struct type name.", {definition.source.id, definition.block->id}});
        recordDefinitions_.emplace(program_.records.size(), definition);
        program_.records.push_back({name, record.byValue, {}, {}});
    }
    for (const auto& definition : enums) {
        const auto& declaration = std::get<Enum>(definition.block->content);
        const SourceLocation location{definition.source.id, definition.block->id};
        const auto name = qualified(definition.source.module, declaration.name);
        if (!validIdentifier(declaration.name) || builtinType(declaration.name) || records_.contains(name) || genericRecords_.contains(name) ||
            !enums_.emplace(name, program_.enums.size()).second)
            return std::unexpected(Diagnostic{"FL022", "Enter a distinct enum type name.", location});
        std::set<std::string> members;
        if (declaration.members.empty())
            return std::unexpected(Diagnostic{"FL022", "An enum requires at least one member.", location});
        for (const auto& member : declaration.members)
            if (!validIdentifier(member) || !members.insert(member).second)
                return std::unexpected(Diagnostic{"FL022", "Enter distinct enum member names.", location});
        if (!declaration.values.empty() && declaration.values.size() != declaration.members.size())
            return std::unexpected(Diagnostic{"FL022", "Choose an enum value for each explicit member.", location});
        std::set<std::int64_t> used;
        ResolvedEnum result{name, declaration.members, {}};
        std::optional<std::int64_t> number = 0;
        for (std::size_t i = 0; i < declaration.members.size(); ++i) {
            if (!declaration.values.empty() && declaration.values[i])
                number = declaration.values[i];
            if (!number || !used.insert(*number).second)
                return std::unexpected(Diagnostic{"FL022", "Enum values must be distinct signed 64-bit integers.", location});
            result.values.push_back(static_cast<std::uint64_t>(*number));
            if (*number == std::numeric_limits<std::int64_t>::max())
                number.reset();
            else
                ++*number;
        }
        program_.enums.push_back(std::move(result));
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
                                      routine.name == "Stack" || routine.name == "Queue")))
            return std::unexpected(Diagnostic{"FL020", "Enter a distinct function or method name.", location});
        if (const auto owner = genericRecords_.find(ownerName); owner != genericRecords_.end()) {
            const auto& record = std::get<Record>(owner->second.block->content);
            if (routine.role == Routine::Role::Constructor ||
                (routine.role == Routine::Role::Property && !routine.typeParameters.empty()))
                return std::unexpected(Diagnostic{"FL028", "Use methods or computed properties on a generic struct.", location});
            for (const auto& parameter : routine.typeParameters)
                if (std::ranges::find(record.typeParameters, parameter.name, &TypeParameter::name) != record.typeParameters.end())
                    return std::unexpected(Diagnostic{"FL028", "Method type parameters must differ from the struct's type parameters.", location});
            genericMethods_[ownerName].push_back(definition);
            continue;
        }
        if (!routine.typeParameters.empty()) {
            if (routine.role != Routine::Role::Ordinary || (!ownerName.empty() && !records_.contains(ownerName)))
                return std::unexpected(Diagnostic{"FL028", "Use type parameters on a function or a method of a concrete struct.", location});
            genericRoutines_[{ownerName, name}].push_back(definition);
            continue;
        }
        Function function;
        function.name = qualified(ownerName, name);
        if (auto ready = fillFunction(function, definition, ownerName); !ready)
            return ready;
        if (!routine.nativeSymbol.empty()) {
            const auto& symbol = routine.nativeSymbol;
            if (!validIdentifier(symbol) || symbol == "main" || (symbol.starts_with("flow_") && !symbol.starts_with("flow_native_")) ||
                !nativeSymbols_.insert(symbol).second)
                return std::unexpected(Diagnostic{"FL030", "Choose a distinct C symbol for the native binding.", location});
            if (!nativeTypeSupported(function.result, true) ||
                !std::ranges::all_of(function.parameters, [&](ValueType type) { return nativeTypeSupported(type, false); }))
                return std::unexpected(Diagnostic{"FL030", "This signature uses a type unavailable in native bindings.", location});
            const auto dependency = std::ranges::find(program_.nativeModules, definition.source.module, &NativeDependency::name);
            if (!routine.nativeAssetSymbol.empty()) {
                const auto& packed = routine.nativeAssetSymbol;
                if (!validIdentifier(packed) || !packed.starts_with("flow_native_") ||
                    !nativeSymbols_.insert(packed).second || function.parameters.size() != 1 ||
                    function.parameters.front() != Type::String)
                    return std::unexpected(Diagnostic{"FL030",
                        "A packed native entry needs a distinct flow_native_ symbol and one string parameter.", location});
                function.nativeAssetSymbol = packed;
            }
            function.nativeSymbol = symbol;
            function.nativeModule = std::size_t(dependency - program_.nativeModules.begin());
        }
        auto& overloads = routines_[{ownerName, name}];
        for (const auto previous : overloads)
            if (routine.role != routineRoles_[previous] || routine.role == Routine::Role::Property ||
                function.parameters == program_.functions[previous].parameters)
                return std::unexpected(Diagnostic{"FL020", "Overloads require distinct parameter types and the same callable kind.", location});
        overloads.push_back(program_.functions.size());
        function.locals = function.parameters;
        program_.functions.push_back(std::move(function));
        routineRoles_.push_back(routine.role);
        routineDefinitions_.push_back(definition);
        routineBindings_.emplace_back();
    }
    return {};
}

std::expected<void, Diagnostic> Analyzer::checkTypeParameters(const Definition& definition,
    std::span<const TypeParameter> parameters)
{
    TypeScope scope(*this, definition.source, nullptr);
    const SourceLocation location{definition.source.id, definition.block->id};
    std::set<std::string> names;
    for (const auto& parameter : parameters) {
        if (!validIdentifier(parameter.name) || builtinType(parameter.name) || !names.insert(parameter.name).second)
            return std::unexpected(Diagnostic{"FL028", "Type parameter names must be distinct identifiers.", location});
        if (!parameter.constraint.empty() && !interfaces_.contains(visibleName(parameter.constraint)))
            return std::unexpected(Diagnostic{"FL028", "Unknown interface constraint '" + parameter.constraint + "'.", location});
    }
    return {};
}

std::expected<void, Diagnostic> Analyzer::checkInterfaces()
{
    struct Signature {
        std::string name;
        ValueType result;
        std::vector<ValueType> parameters;
        Routine::Role role;
    };
    std::map<std::string, std::vector<Signature>, std::less<>> contracts;
    for (const auto& [name, definition] : interfaces_) {
        const SourceLocation location{definition.source.id, definition.block->id};
        if (records_.contains(name) || enums_.contains(name) || genericRecords_.contains(name))
            return std::unexpected(Diagnostic{"FL029", "Interface names must be distinct from other types.", location});
        TypeScope scope(*this, definition.source, nullptr);
        auto& signatures = contracts[name];
        for (const auto& member : std::get<Interface>(definition.block->content).members) {
            auto result = resolveType(member.result, true);
            if (!result || !validIdentifier(member.name) ||
                (member.property && (*result == Type::Void || !member.parameters.empty())))
                return std::unexpected(Diagnostic{"FL029", result ? "Choose a valid member signature." : result.error(), location});
            Signature signature{member.name, *result, {}, member.property ? Routine::Role::Property : Routine::Role::Ordinary};
            std::set<std::string> names{"self"};
            for (const auto& parameter : member.parameters) {
                auto type = resolveType(parameter.type);
                if (!type || !validIdentifier(parameter.name) || parameter.initializer || !names.insert(parameter.name).second)
                    return std::unexpected(Diagnostic{"FL029", type ? "Use distinct parameters without defaults in a contract." : type.error(), location});
                signature.parameters.push_back(*type);
            }
            if (std::ranges::any_of(signatures, [&](const Signature& previous) {
                return previous.name == signature.name && (previous.role != signature.role || previous.parameters == signature.parameters);
            }))
                return std::unexpected(Diagnostic{"FL029", "Interface member signatures must be distinct.", location});
            signatures.push_back(std::move(signature));
        }
    }
    for (const auto& [index, definition] : recordDefinitions_) {
        if (failedRecords_.contains(index))
            continue;
        const auto& record = std::get<Record>(definition.block->content);
        const auto& type = program_.records[index];
        const SourceLocation location{definition.source.id, definition.block->id};
        if (!record.interfaces.empty())
            if (auto methods = specializeMethods(index); !methods)
                return std::unexpected(Diagnostic{"FL029", std::move(methods.error()), location});
        TypeScope scope(*this, definition.source, nullptr);
        std::set<std::string> seen;
        for (const auto& claim : record.interfaces) {
            const auto name = visibleName(claim);
            const auto contract = contracts.find(name);
            if (contract == contracts.end() || !seen.insert(name).second)
                return std::unexpected(Diagnostic{"FL029", "Choose a distinct visible interface for " + type.name + ".", location});
            for (const auto& required : contract->second) {
                const auto found = routines_.find({type.name, required.name});
                if (found != routines_.end() && std::ranges::any_of(found->second, [&](std::size_t routine) {
                    const auto& actual = program_.functions[routine];
                    return routineRoles_[routine] == required.role && actual.result == required.result &&
                        !actual.parameters.empty() &&
                        std::ranges::equal(std::span(actual.parameters).subspan(1), required.parameters);
                }))
                    continue;
                std::string member = required.name;
                if (required.role != Routine::Role::Property) {
                    member += "(";
                    for (std::size_t i = 0; i < required.parameters.size(); ++i)
                        member += (i ? ", " : "") + nameOf(required.parameters[i]);
                    member += ")";
                }
                member += " → " + nameOf(required.result);
                const auto site = found == routines_.end() ? location : program_.functions[found->second.front()].location;
                return std::unexpected(Diagnostic{"FL029", type.name + " must implement " + claim + "." + member + ".", site});
            }
        }
    }
    return {};
}

std::expected<void, Diagnostic> Analyzer::compileRoutine(std::size_t i)
{
    const auto& definition = routineDefinitions_[i];
    TypeScope scopeTypes(*this, definition.source, &routineBindings_[i]);
    const auto& routine = std::get<Routine>(definition.block->content);
    auto& function = program_.functions[i];
    if (!function.nativeSymbol.empty())
        return {};
    Symbols scope = globals_.at(current_->module);
    std::size_t slot = 0;
    if (!routine.owner.empty() && routine.role != Routine::Role::Constructor) {
        const auto type = function.parameters[slot];
        scope.insert_or_assign("self", Symbol{{{false, slot++}, type, {}}, false,
            routine.role != Routine::Role::Property && !program_.records[type.index].byValue});
    }
    for (const auto& parameter : routine.parameters) {
        const auto type = function.parameters[slot];
        scope.insert_or_assign(parameter.name, Symbol{{{false, slot++}, type, {}}, true, true, definition.block});
    }
    auto statements = event(*definition.block, current_->id, std::move(scope), {function.locals, function.result});
    if (!statements)
        return std::unexpected(std::move(statements.error()));
    if (function.result != Type::Void && !endsWithReturn(*statements))
        return std::unexpected(Diagnostic{"FL018", "This routine requires a return value on every path.",
            {current_->id, definition.block->id}});
    function.body = std::move(*statements);
    return {};
}

std::expected<std::vector<Expression>, Diagnostic> Analyzer::sceneArguments(std::size_t index,
    const std::vector<std::string>& input, const Symbols& symbols, const SourceLocation& location)
{
    const auto& signature = sceneSignatures_[index];
    if (input.size() > signature.types.size())
        return std::unexpected(Diagnostic{"FL031", "Too many scene arguments.", location});
    std::vector<Expression> arguments;
    for (std::size_t i = 0; i < signature.types.size(); ++i) {
        const auto& name = signature.parameters[i].name;
        if (i >= input.size() || input[i].empty()) {
            if (!signature.defaults[i])
                return std::unexpected(Diagnostic{"FL031", "Enter a value for scene argument '" + name + "'.", location});
            arguments.push_back(*signature.defaults[i]);
            continue;
        }
        auto value = read(input[i], symbols, signature.types[i]);
        if (!value)
            return std::unexpected(Diagnostic{"FL031", "Scene argument '" + name + "'. " + value.error(), location, input[i]});
        arguments.push_back(std::move(*value));
    }
    return arguments;
}

std::expected<Function, Diagnostic> Analyzer::compileScene(const Definition& definition, std::size_t index)
{
    const auto& scene = *definition.block;
    const auto& document = definition.source.id;
    TypeScope scope(*this, definition.source, nullptr);
    const auto& name = std::get<Scene>(scene.content).name;
    Function function{{}, Type::Void, {}, {}, "Scene " + name, {document, scene.id}};
    function.scene = name;
    const auto& signature = sceneSignatures_[index];
    function.parameters = function.locals = signature.types;
    function.sceneResult = signature.result;
    Frame frame{function.locals, std::nullopt, 0, {}, false, index};
    auto symbols = globals_.at(current_->module);
    for (std::size_t i = 0; i < signature.parameters.size(); ++i) {
        const auto& parameter = signature.parameters[i];
        function.sceneParameters.push_back(parameter.name);
        symbols.insert_or_assign(parameter.name, Symbol{{{false, i}, signature.types[i], {}}, true, true, definition.block});
    }
    function.sceneDeltaTime = frame.local(Type::F64);
    symbols.try_emplace("deltaTime", Symbol{{*function.sceneDeltaTime, Type::F64, {}}, false, false});
    const auto collectTimers = [&](const auto& self, const Block& block) -> std::expected<void, Diagnostic> {
        if (const auto* timer = std::get_if<SceneTimer>(&block.content)) {
            const auto found = symbols.find(timer->name);
            if (!validIdentifier(timer->name) || (found != symbols.end() &&
                (!sceneTimerType_ || found->second.address.type != *sceneTimerType_)))
                return std::unexpected(Diagnostic{"FL032", "Use a timer name distinct from other scene variables.", {document, block.id}});
            if (found == symbols.end()) {
                if (!sceneTimerType_) {
                    sceneTimerType_ = ValueType::indexed(ValueKind::Record, program_.records.size());
                    program_.records.push_back({"SceneTimer", true, {"Remaining", "Interval", "Elapsed"},
                        {Type::F64, Type::F64, Type::Boolean}});
                }
                Address slot{frame.local(*sceneTimerType_), *sceneTimerType_, {}};
                symbols.emplace(timer->name, Symbol{slot, false, false});
                function.sceneTimers.push_back(slot);
            }
        }
        for (const auto& child : block.children)
            if (auto scanned = self(self, child); !scanned)
                return scanned;
        return {};
    };
    if (auto timers = collectTimers(collectTimers, scene); !timers)
        return std::unexpected(std::move(timers.error()));
    const auto phase = [&](ScenePhase requested, Symbols* resultingScope = nullptr)
        -> std::expected<Statements, Diagnostic> {
        const auto found = std::ranges::find_if(scene.children, [&](const Block& block) {
            return std::get<ScenePhase>(block.content) == requested && !block.disabled;
        });
        if (found == scene.children.end()) {
            if (requested == ScenePhase::Update)
                return std::unexpected(Diagnostic{"FL031", "Add On Update to the scene.", function.location});
            return Statements{};
        }
        const SourceLocation location{document, found->id};
        if (requested == ScenePhase::Update)
            function.sceneUpdate = location;
        if (requested == ScenePhase::Draw)
            function.sceneDraw = location;
        const auto point = checkpoint(location, symbols);
        frame.phase = requested;
        auto statements = body(found->children, document, symbols, frame, resultingScope);
        if (statements && point)
            statements->insert(statements->begin(), Statement{Scope{}, {}, {}, point});
        return statements;
    };
    const auto entry = checkpoint(function.location, symbols);
    auto enter = phase(ScenePhase::Enter, &symbols);
    if (!enter)
        return std::unexpected(std::move(enter.error()));
    auto update = phase(ScenePhase::Update);
    if (!update)
        return std::unexpected(std::move(update.error()));
    auto draw = phase(ScenePhase::Draw);
    if (!draw)
        return std::unexpected(std::move(draw.error()));
    auto suspend = phase(ScenePhase::Suspend);
    if (!suspend)
        return std::unexpected(std::move(suspend.error()));
    auto resume = phase(ScenePhase::Resume);
    if (!resume)
        return std::unexpected(std::move(resume.error()));
    auto exit = phase(ScenePhase::Exit);
    if (!exit)
        return std::unexpected(std::move(exit.error()));
    function.body = std::move(*enter);
    if (entry)
        function.body.insert(function.body.begin(), Statement{Scope{}, {}, {}, entry});
    function.body.push_back({TickScene{std::move(*draw), std::move(*suspend), std::move(*resume)}, std::move(*update), std::move(*exit)});
    return function;
}

std::expected<Program, Diagnostic> Analyzer::run(std::span<const Document> documents, bool debug, const RunScenes* preview, const SourceLocation* selectedTest)
{
    debug_ = debug;
    std::set<std::string_view> ids;
    const Block* start = nullptr;
    const Document* startDocument = nullptr;
    std::set<std::string_view> modules;
    std::vector<Definition> records, enums, routines, globals, scenes;
    globals_.try_emplace("");
    for (const auto& document : documents) {
        if (auto result = validate(document); !result)
            return std::unexpected(Diagnostic{"FL001", result.error(), {document.id, {}}});
        if (!ids.insert(document.id).second)
            return std::unexpected(Diagnostic{"FL002", "Source documents must have different IDs.", {document.id, {}}});
        if (document.kind == SheetKind::Module &&
            (!validIdentifier(document.module) || !modules.insert(document.module).second ||
            std::ranges::any_of(builtins, [&](const Builtin& builtin) { return builtin.name.starts_with(document.module + "."); })))
            return std::unexpected(Diagnostic{"FL023", "Choose a unique module name distinct from standard library names.", {document.id, {}}});
        if (document.kind == SheetKind::Tests) {
            if (selectedTest && selectedTest->documentId == document.id) {
                for (const auto& block : document.blocks)
                    if (const auto* test = std::get_if<TestCase>(&block.content); test && block.id == selectedTest->blockId) {
                        start = &block;
                        startDocument = &document;
                        program_.testName = test->name;
                        break;
                    }
            }
            continue;
        }
        globals_.try_emplace(document.module);
        if (document.native) {
            for (const auto& artifact : document.native->artifacts)
                if (!findPublishTarget(artifact.target))
                    return std::unexpected(Diagnostic{"FL030", "Unknown native target '" + artifact.target + "'.", {document.id, {}}});
            program_.nativeModules.push_back({document.module, document.id, *document.native});
        }
        for (const auto& block : document.blocks) {
            if (std::holds_alternative<ApplicationStart>(block.content)) {
                if (selectedTest)
                    continue;
                if (start)
                    return std::unexpected(Diagnostic{"FL003", "The project has more than one On Application Start block.", {document.id, block.id}});
                start = &block;
                startDocument = &document;
            } else if (const auto* scene = std::get_if<Scene>(&block.content)) {
                if (!validIdentifier(scene->name) || !scenes_.emplace(scene->name, scenes.size()).second)
                    return std::unexpected(Diagnostic{"FL031", "Enter a unique scene name.", {document.id, block.id}});
                scenes.push_back({&block, document});
            } else if (std::holds_alternative<Global>(block.content))
                globals.push_back({&block, document});
            else if (const auto* record = std::get_if<Record>(&block.content)) {
                if (record->typeParameters.empty())
                    records.push_back({&block, document});
                else if (!genericRecords_.emplace(qualified(document.module, record->name), Definition{&block, document}).second)
                    return std::unexpected(Diagnostic{"FL019", "Enter a distinct generic type name.", {document.id, block.id}});
            } else if (const auto* contract = std::get_if<Interface>(&block.content)) {
                if (!validIdentifier(contract->name) || builtinType(contract->name) ||
                    !interfaces_.emplace(qualified(document.module, contract->name), Definition{&block, document}).second)
                    return std::unexpected(Diagnostic{"FL029", "Enter a distinct interface name.", {document.id, block.id}});
            }
            else if (std::holds_alternative<Enum>(block.content))
                enums.push_back({&block, document});
            else if (std::holds_alternative<Routine>(block.content))
                routines.push_back({&block, document});
            if (block.exported) {
                if (const auto* routine = std::get_if<Routine>(&block.content))
                    exports_.insert(qualified(document.module, routine->name));
                else if (const auto* record = std::get_if<Record>(&block.content))
                    exports_.insert(qualified(document.module, record->name));
                else if (const auto* contract = std::get_if<Interface>(&block.content))
                    exports_.insert(qualified(document.module, contract->name));
                else if (const auto* enumeration = std::get_if<Enum>(&block.content))
                    exports_.insert(qualified(document.module, enumeration->name));
            }
        }
    }
    for (const auto& [name, definition] : genericRecords_) {
        const auto& record = std::get<Record>(definition.block->content);
        const SourceLocation location{definition.source.id, definition.block->id};
        if (!validIdentifier(record.name) || builtinType(record.name) ||
            record.name == "List" || record.name == "Array" || record.name == "Dictionary" ||
            record.name == "Stack" || record.name == "Queue" || record.name == "Optional" || record.name == "Result")
            return std::unexpected(Diagnostic{"FL028", "Choose a distinct generic type name.", location});
        if (auto checked = checkTypeParameters(definition, record.typeParameters); !checked)
            return std::unexpected(checked.error());
        std::set<std::string> fields;
        for (const auto& field : record.fields)
            if (!validIdentifier(field.name) || !fields.insert(field.name).second)
                return std::unexpected(Diagnostic{"FL028", "Generic fields require distinct names.", location});
    }
    for (const auto& definition : routines)
        if (auto checked = checkTypeParameters(definition, std::get<Routine>(definition.block->content).typeParameters); !checked)
            return std::unexpected(checked.error());
    if (auto result = registerTypes(records, enums, routines); !result)
        return std::unexpected(std::move(result.error()));
    const auto concreteFunctions = program_.functions.size();
    current_ = nullptr;
    for (const auto numeric : numericTypes) {
        const auto name = std::string("Optional<") + std::string(typeName(numeric)) + ">";
        checkedTypes_.emplace(numeric, *resolveType(name));
    }
    for (const auto& builtin : builtins) {
        const auto type = builtinType(builtin.result);
        builtinResults_.emplace(builtin.id, *resolveType(type ? DeclaredType(*type) : DeclaredType(std::string(builtin.result)), true));
        auto& arguments = builtinInputs_[builtin.id];
        for (const auto& parameter : builtin.arguments()) {
            arguments.push_back(*resolveType(parameter.declaredType()));
            if (!parameter.initializer.empty()) {
                auto& defaults = builtinDefaults_[builtin.id];
                defaults.resize(arguments.size());
                const auto literal = parseExpression(parameter.initializer);
                if (!literal)
                    return std::unexpected(Diagnostic{"FL024", literal.error(), {}});
                auto value = readLiteral(*literal, arguments.back());
                if (!value || value->type != arguments.back())
                    return std::unexpected(Diagnostic{"FL024", "Invalid standard library default.", {}});
                defaults.back() = std::move(*value);
            }
        }
        if (const auto found = builtinDefaults_.find(builtin.id); found != builtinDefaults_.end())
            found->second.resize(arguments.size());
    }
    compilingDefaults_ = true;
    for (std::size_t i = 0; i < records.size(); ++i) {
        current_ = &records[i].source;
        const auto& declaration = std::get<Record>(records[i].block->content);
        auto defaults = compileDefaults(records[i], declaration.fields, program_.records[i].fields);
        if (!defaults)
            return std::unexpected(std::move(defaults.error()));
        recordDefaults_.emplace(i, std::move(*defaults));
    }
    for (std::size_t i = 0; i < concreteFunctions; ++i) {
        const auto& definition = routineDefinitions_[i];
        current_ = &definition.source;
        const auto& declaration = std::get<Routine>(definition.block->content);
        const auto& parameters = program_.functions[i].parameters;
        auto defaults = compileDefaults(definition, declaration.parameters,
            std::span(parameters).last(declaration.parameters.size()));
        if (!defaults)
            return std::unexpected(std::move(defaults.error()));
        routineDefaults_.push_back(std::move(*defaults));
    }
    for (const auto& definition : scenes) {
        TypeScope scope(*this, definition.source, nullptr);
        const auto& scene = std::get<Scene>(definition.block->content);
        SceneSignature signature{{}, scene.parameters, {}, {}};
        if (scene.result != DeclaredType{Type::Void}) {
            auto result = resolveType(std::string("Optional<") + std::string(typeName(scene.result)) + ">");
            if (!result)
                return std::unexpected(Diagnostic{"FL031", "Scene result. " + result.error(), {definition.source.id, definition.block->id}});
            signature.result = *result;
            program_.usesSceneResults = true;
        }
        std::set<std::string> names{"self"};
        for (const auto& parameter : signature.parameters) {
            auto type = resolveType(parameter.type);
            if (!type || *type == Type::Void || !validIdentifier(parameter.name) || !names.insert(parameter.name).second)
                return std::unexpected(Diagnostic{"FL031", type ? "Enter distinct scene parameter names and value types." : type.error(),
                    {definition.source.id, definition.block->id}});
            signature.types.push_back(*type);
        }
        auto defaults = compileDefaults(definition, signature.parameters, signature.types);
        if (!defaults)
            return std::unexpected(std::move(defaults.error()));
        signature.defaults = std::move(*defaults);
        sceneSignatures_.push_back(std::move(signature));
    }
    compilingDefaults_ = false;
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
            return std::unexpected(Diagnostic{"FL007", std::move(value.error()), location, global.initializer});
        value->debugPoint = checkpoint(location, symbols);
        symbols.emplace(global.name, Symbol{{{true, program_.globals.size()}, *type, {}}, !global.constant, !global.constant});
        program_.globals.push_back(std::move(*value));
    }
    const auto collect = [&](const Diagnostic& error) {
        if (!diagnostics_)
            return false;
        diagnostics_->push_back(error);
        return true;
    };
    initializingGlobals_ = false;
    for (std::size_t i = 0; i < concreteFunctions; ++i)
        if (auto result = compileRoutine(i); !result && !collect(result.error()))
            return std::unexpected(result.error());
    if (!start)
        return std::unexpected(selectedTest ? Diagnostic{"FL040", "The selected test no longer exists.", *selectedTest} :
            Diagnostic{"FL008", "Add an On Application Start block to the project.", {}});
    current_ = startDocument;
    program_.entryLocation = {current_->id, start->id};
    auto statements = event(*start, current_->id, globals_.at(current_->module),
        {program_.locals, std::nullopt, 0, {}, selectedTest == nullptr});
    if (statements)
        program_.body = std::move(*statements);
    else if (!collect(statements.error()))
        return std::unexpected(std::move(statements.error()));
    if (preview) {
        if (!runsScenes_)
            return std::unexpected(Diagnostic{"FL031", "Add Run Scenes to On Application Start before running from a scene.", program_.entryLocation});
        const auto destination = scenes_.find(preview->initial);
        if (destination == scenes_.end())
            return std::unexpected(Diagnostic{"FL031", "The selected scene no longer exists.", program_.entryLocation});
        auto arguments = sceneArguments(destination->second, preview->arguments, globals_.at(current_->module), program_.entryLocation);
        if (!arguments)
            return std::unexpected(std::move(arguments.error()));
        program_.scenePreview = CallScenes{destination->second, std::move(*arguments)};
    }
    std::vector<Function> sceneBodies;
    for (std::size_t i = 0; i < scenes.size(); ++i) {
        auto compiled = compileScene(scenes[i], i);
        if (compiled)
            sceneBodies.push_back(std::move(*compiled));
        else if (!collect(compiled.error()))
            return std::unexpected(std::move(compiled.error()));
    }
    std::set<std::size_t> compiled;
    while (compiled.size() < usedSpecializations_.size()) {
        const auto next = std::ranges::find_if(usedSpecializations_, [&](std::size_t index) { return !compiled.contains(index); });
        const auto index = *next;
        compiled.insert(index);
        if (auto result = compileRoutine(index); !result && !collect(result.error()))
            return std::unexpected(result.error());
    }
    if (diagnostics_ && !diagnostics_->empty())
        return std::unexpected(diagnostics_->front());
    if (auto result = checkInterfaces(); !result)
        return std::unexpected(result.error());
    for (auto& scene : sceneBodies) {
        program_.sceneFunctions.push_back(program_.functions.size());
        program_.functions.push_back(std::move(scene));
    }
    std::vector<int> layouts(program_.records.size());
    for (const auto& [index, definition] : recordDefinitions_)
        if (recursiveLayout(index, layouts))
            return std::unexpected(Diagnostic{"FL019", "Value struct fields cannot contain a recursive inline layout.",
                {definition.source.id, definition.block->id}});
    return std::move(program_);
}

} // namespace

std::expected<Program, Diagnostic> analyze(std::span<const Document> documents, bool debug, const RunScenes* scenePreview,
    const SourceLocation* test, std::vector<Diagnostic>* errors, ExpressionArgumentHints* argumentHints)
{
    if (errors)
        errors->clear();
    if (argumentHints)
        argumentHints->clear();
    auto result = Analyzer(errors, argumentHints).run(documents, debug, scenePreview, test);
    if (!result && errors && errors->empty())
        errors->push_back(result.error());
    return result;
}

std::expected<std::vector<std::string_view>, Diagnostic> references(
    std::span<const Document> documents, const SymbolQuery& query, const SourceLocation* test)
{
    std::vector<std::string_view> tokens;
    if (auto result = Analyzer(query, tokens).run(documents, false, nullptr, test); !result)
        return std::unexpected(std::move(result.error()));
    return tokens;
}

} // namespace flow
