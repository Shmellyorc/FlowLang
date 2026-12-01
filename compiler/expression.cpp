#include "compiler/expression.h"

#include <llvm/ADT/APFloat.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/Error.h>

#include <algorithm>
#include <charconv>
#include <limits>

namespace flow {
namespace {

bool letter(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

bool digit(char ch)
{
    return ch >= '0' && ch <= '9';
}

struct Operator {
    std::string_view text;
    int precedence;
};

constexpr Operator operators[]{
    {"||", 1}, {"&&", 2}, {"==", 3}, {"!=", 3}, {"<=", 4}, {">=", 4},
    {"<", 4}, {">", 4}, {"+", 5}, {"-", 5}, {"*", 6}, {"/", 6}, {"%", 6},
};

class Parser {
public:
    explicit Parser(std::string_view source) : source_(source) {}

    std::expected<Syntax, std::string> run()
    {
        auto result = expression(1);
        if (result && !rest().empty())
            return fail("Unexpected text after the expression");
        return result;
    }

private:
    std::string_view rest()
    {
        const auto first = source_.find_first_not_of(" \t\n\r", position_);
        position_ = first == std::string_view::npos ? source_.size() : first;
        return source_.substr(position_);
    }

    std::unexpected<std::string> fail(std::string message) const
    {
        return std::unexpected(std::move(message) + " at byte " + std::to_string(position_ + 1) + ".");
    }

    bool take(char token)
    {
        if (!rest().starts_with(token))
            return false;
        ++position_;
        return true;
    }

    std::string_view name()
    {
        const auto input = rest();
        if (input.empty() || !letter(input.front()))
            return {};
        std::size_t length = 1;
        while (length < input.size() && (letter(input[length]) || digit(input[length])))
            ++length;
        position_ += length;
        return input.substr(0, length);
    }

    std::expected<Syntax, std::string> expression(int minimum)
    {
        const auto start = position_;
        auto left = unary();
        if (!left)
            return left;
        for (;;) {
            const auto input = rest();
            const auto op = std::ranges::find_if(operators, [&](const auto& item) {
                return input.starts_with(item.text);
            });
            if (op == std::end(operators) || op->precedence < minimum) {
                left->extent = source_.substr(start, position_ - start);
                return left;
            }
            if (++nodes_ > 512)
                return fail("The expression is too complex");
            position_ += op->text.size();
            auto right = expression(op->precedence + 1);
            if (!right)
                return right;
            Syntax combined{SyntaxKind::Binary, std::string(op->text), {}};
            combined.children.push_back(std::move(*left));
            combined.children.push_back(std::move(*right));
            left = std::move(combined);
        }
    }

    std::expected<Syntax, std::string> unary()
    {
        if (++nodes_ > 512)
            return fail("The expression is too complex");
        const auto input = rest();
        if (!input.empty() && std::string_view("!+-").contains(input.front())) {
            const char op = input.front();
            ++position_;
            auto operand = unary();
            if (!operand)
                return operand;
            if (op == '-' && operand->numericLiteral() && !operand->text.starts_with('-')) {
                operand->text.insert(operand->text.begin(), '-');
                return operand;
            }
            Syntax result{SyntaxKind::Prefix, std::string(1, op), {}};
            result.children.push_back(std::move(*operand));
            return result;
        }
        const auto start = position_;
        auto result = primary();
        if (!result)
            return result;
        for (;;) {
            if (take('.')) {
                if (++nodes_ > 512)
                    return fail("The expression is too complex");
                auto field = name();
                if (field.empty())
                    return fail("Expected a member name");
                Syntax member{SyntaxKind::Member, std::string(field), {}, field};
                member.children.push_back(std::move(*result));
                result = std::move(member);
            } else if ((result->kind == SyntaxKind::Name || result->kind == SyntaxKind::Member) &&
                       result->typeArguments.empty() && typeArguments(*result)) {
                continue;
            } else if (take('[')) {
                auto index = expression(1);
                if (!index)
                    return index;
                if (!take(']'))
                    return fail("Expected a closing bracket");
                Syntax access{SyntaxKind::Index, {}, {}};
                access.children.push_back(std::move(*result));
                access.children.push_back(std::move(*index));
                result = std::move(access);
            } else if (take('(')) {
                if (++nodes_ > 512)
                    return fail("The expression is too complex");
                Syntax call{SyntaxKind::Call, {}, {}};
                call.children.push_back(std::move(*result));
                if (!take(')')) {
                    do {
                        const auto begin = position_;
                        auto label = name();
                        if (label.empty() || rest().starts_with("::") || !take(':')) {
                            position_ = begin;
                            label = {};
                        }
                        auto argument = expression(1);
                        if (!argument)
                            return argument;
                        argument->argumentName = label;
                        call.children.push_back(std::move(*argument));
                    } while (take(','));
                    if (!take(')'))
                        return fail("Expected a closing parenthesis");
                }
                call.token = source_.substr(start, position_ - start);
                result = std::move(call);
            } else {
                return result;
            }
        }
    }

    bool typeArguments(Syntax& result)
    {
        const auto input = rest();
        const bool explicitMarker = input.starts_with("::<");
        const std::size_t prefix = explicitMarker ? 2 : 0;
        if (!input.substr(prefix).starts_with('<'))
            return false;
        int depth = 0;
        for (std::size_t i = prefix; i < input.size(); ++i) {
            if (input[i] == '<') {
                if (++depth > 32)
                    return false;
            } else if (input[i] == '>' && --depth == 0) {
                if (!explicitMarker && !trimType(input.substr(i + 1)).starts_with('('))
                    return false;
                const auto arguments = input.substr(prefix, i - prefix + 1);
                const auto base = std::string(result.token) + std::string(arguments);
                const auto parameters = typeApplication(base);
                if (!parameters)
                    return false;
                for (const auto item : parameters->arguments)
                    if (item.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.,<> \t\r\n") != item.npos)
                        return false;
                for (const auto item : parameters->arguments)
                    result.typeArguments.push_back(arguments.substr(item.data() - base.data() - result.token.size(), item.size()));
                position_ += i + 1;
                return true;
            }
        }
        return false;
    }

    std::expected<Syntax, std::string> primary()
    {
        const auto input = rest();
        if (input.empty())
            return fail("Expected an expression");
        if (take('(')) {
            auto result = expression(1);
            if (result && !take(')'))
                return fail("Expected a closing parenthesis");
            return result;
        }
        if (digit(input.front())) {
            std::size_t length = 0;
            const auto digits = [&] {
                while (length < input.size() && digit(input[length]))
                    ++length;
            };
            digits();
            bool decimal = false;
            if (length + 1 < input.size() && input[length] == '.' && digit(input[length + 1])) {
                decimal = true;
                ++length;
                digits();
            }
            if (length < input.size() && (input[length] == 'e' || input[length] == 'E')) {
                decimal = true;
                ++length;
                if (length < input.size() && (input[length] == '+' || input[length] == '-'))
                    ++length;
                digits();
            }
            position_ += length;
            return Syntax{decimal ? SyntaxKind::Decimal : SyntaxKind::Integer, std::string(input.substr(0, length)), {}};
        }
        if (input.starts_with("$\""))
            return quoted('"', true);
        if (input.front() == '"' || input.front() == '\'')
            return quoted(input.front(), false);
        const auto identifier = name();
        if (!identifier.empty())
            return Syntax{identifier == "true" || identifier == "false" ? SyntaxKind::Boolean : SyntaxKind::Name,
                          std::string(identifier), {}, identifier};
        return fail("Expected a value, variable, or call");
    }

    std::expected<Syntax, std::string> quoted(char quote, bool interpolate)
    {
        const auto start = position_;
        position_ += interpolate ? 2 : 1;
        std::string text;
        Syntax result{interpolate ? SyntaxKind::Interpolation : quote == '"' ? SyntaxKind::String :
            SyntaxKind::Character, {}, {}};
        const auto flush = [&] {
            if (!text.empty()) {
                result.children.push_back({SyntaxKind::String, std::move(text), {}});
                text.clear();
            }
        };
        while (position_ < source_.size()) {
            const char ch = source_[position_++];
            if (ch == quote) {
                if (interpolate)
                    flush();
                else
                    result.text = std::move(text);
                result.token = source_.substr(start, position_ - start);
                return result;
            }
            if (ch == '\n' || ch == '\r' || ch == '\0')
                return fail("Use an escape for control characters in a literal");
            if (interpolate && (ch == '{' || ch == '}')) {
                if (position_ < source_.size() && source_[position_] == ch) {
                    ++position_;
                    text += ch;
                    continue;
                }
                if (ch == '}')
                    return fail("Use }} for a literal closing brace");
                flush();
                auto value = expression(1);
                if (!value)
                    return value;
                if (!take('}'))
                    return fail("Expected a closing interpolation brace");
                result.children.push_back(std::move(*value));
            } else if (ch == '\\') {
                if (position_ == source_.size())
                    break;
                switch (source_[position_++]) {
                case '\\': text += '\\'; break;
                case '"': text += '"'; break;
                case '\'': text += '\''; break;
                case '0': text += '\0'; break;
                case 'n': text += '\n'; break;
                case 'r': text += '\r'; break;
                case 't': text += '\t'; break;
                default: return fail("Unknown escape sequence");
                }
            } else {
                text += ch;
            }
        }
        return fail("Expected a closing quote");
    }

    std::string_view source_;
    std::size_t position_ = 0;
    int nodes_ = 0;
};

std::optional<std::uint64_t> character(std::string_view utf8)
{
    if (utf8.empty() || utf8.size() > 4)
        return std::nullopt;
    const auto first = static_cast<unsigned char>(utf8.front());
    if (utf8.size() == 1)
        return first < 128 ? std::optional<std::uint64_t>(first) : std::nullopt;
    const unsigned prefix = (0xFFu << (7 - utf8.size())) & 0xFFu;
    const unsigned mask = (0xFFu << (8 - utf8.size())) & 0xFFu;
    if ((first & prefix) != mask)
        return std::nullopt;
    std::uint64_t codepoint = first & ~prefix;
    for (const char ch : utf8.substr(1)) {
        const auto byte = static_cast<unsigned char>(ch);
        if ((byte & 0xC0u) != 0x80u)
            return std::nullopt;
        codepoint = (codepoint << 6) | (byte & 0x3Fu);
    }
    constexpr std::uint64_t minimum[]{0, 0, 0x80, 0x800, 0x10000};
    if (codepoint < minimum[utf8.size()] || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF))
        return std::nullopt;
    return codepoint;
}

} // namespace

int integerBits(ValueType type)
{
    switch (type.scalar) {
    case Type::I8: case Type::U8: return 8;
    case Type::I16: case Type::U16: return 16;
    case Type::I32: case Type::U32: return 32;
    case Type::Integer: case Type::U64: return 64;
    default: return 0;
    }
}

bool isUnsigned(ValueType type)
{
    return type.kind == ValueKind::Scalar && type.scalar >= Type::U8 && type.scalar <= Type::U64;
}

bool isFloat(ValueType type)
{
    return type == Type::F32 || type == Type::F64;
}

bool isNumeric(ValueType type)
{
    return integerBits(type) != 0 || isFloat(type);
}

bool Syntax::numericLiteral() const
{
    return kind == SyntaxKind::Integer || kind == SyntaxKind::Decimal;
}

std::string syntaxName(const Syntax& expression)
{
    if (expression.kind == SyntaxKind::Name)
        return expression.text;
    if (expression.kind == SyntaxKind::Member) {
        auto prefix = syntaxName(expression.children.front());
        if (!prefix.empty())
            return prefix + "." + expression.text;
    }
    return {};
}

bool validIdentifier(std::string_view name)
{
    return !name.empty() && name != "true" && name != "false" && letter(name.front()) &&
        std::ranges::all_of(name, [](char ch) { return letter(ch) || digit(ch); });
}

std::expected<Syntax, std::string> parseExpression(std::string_view source)
{
    return Parser(source).run();
}

std::expected<Expression, std::string> readLiteral(const Syntax& value, std::optional<ValueType> expected)
{
    switch (value.kind) {
    case SyntaxKind::Boolean: return Expression{Type::Boolean, value.text == "true"};
    case SyntaxKind::String: return Expression{Type::String, value.text};
    case SyntaxKind::Character:
        if (auto codepoint = character(value.text))
            return Expression{Type::Character, *codepoint};
        return std::unexpected("A char literal must contain one Unicode character.");
    default: break;
    }
    const ValueType type = expected && isNumeric(*expected) ? *expected :
        value.kind == SyntaxKind::Decimal ? Type::F64 : Type::Integer;
    const auto* end = value.text.data() + value.text.size();
    if (isFloat(type)) {
        const bool single = type == Type::F32;
        llvm::APFloat number(single ? llvm::APFloat::IEEEsingle() : llvm::APFloat::IEEEdouble());
        auto status = number.convertFromString(value.text, llvm::APFloat::rmNearestTiesToEven);
        if (!status) {
            llvm::consumeError(status.takeError());
        } else if (number.isFinite() && !(*status & llvm::APFloat::opInvalidOp) &&
                   !((*status & llvm::APFloat::opUnderflow) && number.isZero())) {
            return Expression{type, single ? static_cast<double>(number.convertToFloat()) : number.convertToDouble()};
        }
        return std::unexpected("Floating-point literal is out of range or malformed.");
    }
    if (value.kind != SyntaxKind::Integer)
        return std::unexpected("An integer type requires an integer expression.");
    const bool negative = value.text.starts_with('-');
    const auto bits = integerBits(type);
    const auto positiveLimit = isUnsigned(type)
        ? std::numeric_limits<std::uint64_t>::max() >> (64 - bits)
        : std::numeric_limits<std::uint64_t>::max() >> (65 - bits);
    std::uint64_t magnitude{};
    const auto [next, error] = std::from_chars(value.text.data() + negative, end, magnitude);
    if (next != end || error != std::errc{} || (negative && isUnsigned(type)) ||
        magnitude > positiveLimit + static_cast<unsigned>(negative))
        return std::unexpected("Integer literal is out of range for " + std::string(typeName(type.scalar)) + ".");
    return Expression{type, negative ? std::uint64_t{0} - magnitude : magnitude};
}

Opcode comparisonOpcode(Comparison operation)
{
    switch (operation) {
    case Comparison::Equal: return Opcode::Equal;
    case Comparison::NotEqual: return Opcode::NotEqual;
    case Comparison::Less: return Opcode::Less;
    case Comparison::LessEqual: return Opcode::LessEqual;
    case Comparison::Greater: return Opcode::Greater;
    case Comparison::GreaterEqual: return Opcode::GreaterEqual;
    }
    return Opcode::Equal;
}

} // namespace flow
