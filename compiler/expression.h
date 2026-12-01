#pragma once

#include "compiler/analysis.h"

namespace flow {

enum class SyntaxKind { Name, Integer, Decimal, String, Character, Boolean, Interpolation, Prefix, Binary, Member, Index, Call };

struct Syntax {
    SyntaxKind kind;
    std::string text;
    std::vector<Syntax> children;
    // These views borrow the source passed to parseExpression.
    std::string_view token;
    std::string_view extent;
    std::vector<std::string_view> typeArguments;
    std::string_view argumentName;
    bool numericLiteral() const;
};

std::string syntaxName(const Syntax& expression);
bool validIdentifier(std::string_view name);
std::expected<Syntax, std::string> parseExpression(std::string_view source);
std::expected<Expression, std::string> readLiteral(const Syntax& syntax, std::optional<ValueType> expected);
Opcode comparisonOpcode(Comparison operation);

} // namespace flow
