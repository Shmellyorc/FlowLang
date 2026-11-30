#pragma once

#include "compiler/analysis.h"

namespace flow {

enum class SyntaxKind { Name, Integer, Decimal, String, Character, Boolean, Prefix, Binary, Member, Index, Call };

struct Syntax {
    SyntaxKind kind;
    std::string text;
    std::vector<Syntax> children;
    bool numericLiteral() const;
};

bool validIdentifier(std::string_view name);
std::expected<Syntax, std::string> parseExpression(std::string_view source);
std::expected<Expression, std::string> readLiteral(const Syntax& syntax, std::optional<ValueType> expected);
Opcode comparisonOpcode(Comparison operation);

} // namespace flow
