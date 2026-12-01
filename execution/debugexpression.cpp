#include "execution/debugexpression.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QObject>

#include <algorithm>
#include <bit>
#include <limits>

namespace flow::execution {

WatchValue fromVariable(const QJsonObject& value)
{
    return {value["kind"].toString(), value["value"].toString(), value["truncated"].toBool()};
}

QString displayed(const WatchValue& value)
{
    if (value.kind == "string") {
        auto literal = QJsonDocument(QJsonArray{value.text}).toJson(QJsonDocument::Compact);
        return QString::fromUtf8(literal.sliced(1, literal.size() - 2)) + (value.truncated ? "…" : "");
    }
    if (value.kind == "collection")
        return QObject::tr("%1 items").arg(value.text);
    return value.text + (value.truncated ? "…" : "");
}

namespace {

std::optional<QString> pathOf(const Syntax& syntax)
{
    if (syntax.kind == SyntaxKind::Name)
        return QString::fromStdString(syntax.text);
    if (syntax.kind == SyntaxKind::Member)
        if (const auto parent = pathOf(syntax.children.front()))
            return *parent + '.' + QString::fromStdString(syntax.text);
    return std::nullopt;
}

Evaluation boolean(bool value)
{
    return WatchValue{"boolean", value ? QStringLiteral("true") : QStringLiteral("false")};
}

bool numeric(const WatchValue& value)
{
    return value.kind == "integer" || value.kind == "float" || value.kind == "unsigned";
}

template<class T>
std::optional<bool> compare(QStringView op, T first, T second)
{
    if (op == u"==") return first == second;
    if (op == u"!=") return first != second;
    if (op == u"<") return first < second;
    if (op == u"<=") return first <= second;
    if (op == u">") return first > second;
    if (op == u">=") return first >= second;
    return std::nullopt;
}

Evaluation jsonValue(const WatchValue& source, const QString& member, std::optional<qsizetype> index)
{
    if (source.kind != "json")
        return std::unexpected(QObject::tr("This value has no such preview field."));
    if (source.truncated || source.text == "<invalid>")
        return std::unexpected(QObject::tr("A complete JSON value is required."));
    const auto parsed = QJsonDocument::fromJson(QByteArray("[") + source.text.toUtf8() + ']');
    if (parsed.array().isEmpty())
        return std::unexpected(QObject::tr("A complete JSON value is required."));
    const auto parent = parsed.array().first();
    QJsonValue value = QJsonValue::Undefined;
    if (index) {
        const auto array = parent.toArray();
        if (*index >= 0 && *index < array.size())
            value = array.at(*index);
    } else {
        value = parent.toObject().value(member);
    }
    if (value.isUndefined())
        return std::unexpected(QObject::tr("The JSON value has no such member."));
    if (value.isString())
        return WatchValue{"string", value.toString()};
    if (value.isBool())
        return boolean(value.toBool());
    if (value.isDouble()) {
        const auto number = value.toDouble();
        const auto integer = value.toInteger();
        if (number == static_cast<double>(integer))
            return WatchValue{"integer", QString::number(integer)};
        return WatchValue{"float", QString::number(number, 'g', 17)};
    }
    if (value.isNull())
        return WatchValue{"json", "null"};
    const auto nested = value.isObject() ? QJsonDocument(value.toObject()) : QJsonDocument(value.toArray());
    return WatchValue{"json", QString::fromUtf8(nested.toJson(QJsonDocument::Compact))};
}

Evaluation evaluate(const Syntax& syntax, const QHash<QString, WatchValue>& values)
{
    if (syntax.kind == SyntaxKind::Interpolation) {
        QString result;
        for (const auto& child : syntax.children) {
            if (child.kind == SyntaxKind::String && child.extent.empty()) {
                result += QString::fromStdString(child.text);
            } else {
                const auto value = evaluate(child, values);
                if (!value)
                    return value;
                result += value->text + (value->truncated ? "…" : "");
            }
            if (result.size() > 8192)
                return std::unexpected(QObject::tr("Debug message exceeds 8,192 characters."));
        }
        return WatchValue{"string", result};
    }
    const auto token = QString::fromStdString(syntax.text);
    if (const auto path = pathOf(syntax)) {
        if (const auto found = values.constFind(*path); found != values.cend())
            return *found;
        if (syntax.kind == SyntaxKind::Name)
            return std::unexpected(QObject::tr("%1 is out of scope").arg(*path));
    }
    if (syntax.kind == SyntaxKind::Member || syntax.kind == SyntaxKind::Index) {
        const auto parent = evaluate(syntax.children.front(), values);
        if (!parent)
            return parent;
        if (syntax.kind == SyntaxKind::Member)
            return jsonValue(*parent, token, {});
        const auto index = evaluate(syntax.children[1], values);
        if (!index)
            return index;
        if (index->kind == "string")
            return jsonValue(*parent, index->text, {});
        bool valid = false;
        const auto offset = index->text.toLongLong(&valid);
        if (!valid || index->kind != "integer" || offset > std::numeric_limits<qsizetype>::max() ||
            offset < std::numeric_limits<qsizetype>::min())
            return std::unexpected(QObject::tr("Use an integer index or string key."));
        return jsonValue(*parent, {}, static_cast<qsizetype>(offset));
    }

    if (syntax.kind == SyntaxKind::Integer || syntax.kind == SyntaxKind::Decimal ||
        syntax.kind == SyntaxKind::String || syntax.kind == SyntaxKind::Boolean || syntax.kind == SyntaxKind::Character) {
        const auto literal = readLiteral(syntax, {});
        if (!literal)
            return std::unexpected(QString::fromStdString(literal.error()));
        if (literal->type == Type::String)
            return WatchValue{"string", QString::fromStdString(std::get<std::string>(literal->value))};
        if (literal->type == Type::Boolean)
            return boolean(std::get<bool>(literal->value));
        if (literal->type == Type::Character) {
            const auto character = static_cast<char32_t>(std::get<std::uint64_t>(literal->value));
            return WatchValue{"character", QString::fromUcs4(&character, 1)};
        }
        if (literal->type == Type::F64)
            return WatchValue{"float", QString::number(std::get<double>(literal->value), 'g', 17)};
        return WatchValue{"integer", QString::number(std::get<std::uint64_t>(literal->value))};
    }

    if (syntax.kind != SyntaxKind::Prefix && syntax.kind != SyntaxKind::Binary)
        return std::unexpected(QObject::tr("Debug expressions support read-only values and operators."));
    if (syntax.kind == SyntaxKind::Prefix && syntax.numericLiteral()) {
        const auto literal = readLiteral(syntax, {});
        if (!literal)
            return std::unexpected(QString::fromStdString(literal.error()));
        if (literal->type == Type::F64)
            return WatchValue{"float", QString::number(std::get<double>(literal->value), 'g', 17)};
        return WatchValue{"integer", QString::number(std::bit_cast<std::int64_t>(std::get<std::uint64_t>(literal->value)))};
    }

    auto left = evaluate(syntax.children.front(), values);
    if (!left)
        return left;
    if (syntax.kind == SyntaxKind::Prefix) {
        if (token == "!" && left->kind == "boolean")
            return boolean(left->text != "true");
        if (numeric(*left) && token == "+")
            return left;
        if (token == "-" && left->kind == "float")
            return WatchValue{"float", QString::number(-left->text.toDouble(), 'g', 17)};
        if (token == "-" && (left->kind == "integer" || left->kind == "unsigned")) {
            const auto bits = left->kind == "unsigned" ? left->text.toULongLong() :
                static_cast<quint64>(left->text.toLongLong());
            const quint64 result = quint64{0} - bits;
            return WatchValue{left->kind, left->kind == "unsigned" ? QString::number(result) :
                QString::number(std::bit_cast<qint64>(result))};
        }
        return std::unexpected(QObject::tr("The operator does not accept this type."));
    }

    if ((token == "&&" || token == "||") && left->kind == "boolean") {
        const bool first = left->text == "true";
        if ((token == "&&" && !first) || (token == "||" && first))
            return boolean(first);
    }
    auto right = evaluate(syntax.children[1], values);
    if (!right)
        return right;
    if (left->truncated || right->truncated)
        return std::unexpected(QObject::tr("This operation requires the complete value."));
    if (left->kind == "boolean" && right->kind == "boolean") {
        if (token == "&&" || token == "||")
            return right;
    }

    if (numeric(*left) && numeric(*right)) {
        if (left->kind == "float" || right->kind == "float") {
            const auto a = left->text.toDouble(), b = right->text.toDouble();
            if (auto result = compare(token, a, b)) return boolean(*result);
            double result = 0;
            if (token == "+") result = a + b;
            else if (token == "-") result = a - b;
            else if (token == "*") result = a * b;
            else if (token == "/") result = a / b;
            else return std::unexpected(QObject::tr("Use an integer for remainder."));
            return WatchValue{"float", QString::number(result, 'g', 17)};
        }

        const bool unsignedResult = left->kind == "unsigned" || right->kind == "unsigned";
        if (unsignedResult && (left->text.startsWith('-') || right->text.startsWith('-')))
            return std::unexpected(QObject::tr("Cannot mix a negative value with an unsigned integer."));
        const auto a = unsignedResult ? left->text.toULongLong() : static_cast<quint64>(left->text.toLongLong());
        const auto b = unsignedResult ? right->text.toULongLong() : static_cast<quint64>(right->text.toLongLong());
        const auto sa = std::bit_cast<qint64>(a), sb = std::bit_cast<qint64>(b);
        const auto comparison = unsignedResult ? compare(token, a, b) : compare(token, sa, sb);
        if (comparison)
            return boolean(*comparison);
        quint64 result = 0;
        if (token == "+") result = a + b;
        else if (token == "-") result = a - b;
        else if (token == "*") result = a * b;
        else if (token == "/" || token == "%") {
            if (b == 0 || (!unsignedResult && sa == std::numeric_limits<qint64>::min() && sb == -1))
                return std::unexpected(QObject::tr("Invalid integer division"));
            result = unsignedResult ? (token == "/" ? a / b : a % b) :
                static_cast<quint64>(token == "/" ? sa / sb : sa % sb);
        } else {
            return std::unexpected(QObject::tr("Unsupported numeric operator"));
        }
        return unsignedResult ? WatchValue{"unsigned", QString::number(result)} :
            WatchValue{"integer", QString::number(std::bit_cast<qint64>(result))};
    }
    if (left->kind == right->kind && (left->kind == "string" || left->kind == "enum" ||
                                      left->kind == "boolean" || left->kind == "character"))
        if (const auto result = compare(token, left->text, right->text))
            return boolean(*result);
    return std::unexpected(QObject::tr("The operator does not accept these types."));
}

} // namespace

std::expected<DebugExpression, QString> DebugExpression::parse(const QString& expression)
{
    auto source = std::make_shared<const std::string>(expression.toStdString());
    auto syntax = parseExpression(*source);
    if (!syntax)
        return std::unexpected(QString::fromStdString(syntax.error()));
    QSet<QString> names;
    const auto visit = [&](const auto& self, const Syntax& node) -> bool {
        if (node.kind == SyntaxKind::Call)
            return false;
        if (const auto path = pathOf(node))
            names.insert(*path);
        return std::ranges::all_of(node.children, [&](const Syntax& child) { return self(self, child); });
    };
    if (!visit(visit, *syntax))
        return std::unexpected(QObject::tr("Debug expressions cannot call functions."));
    return DebugExpression{std::move(source), std::move(*syntax), std::move(names)};
}

Evaluation DebugExpression::evaluate(const QHash<QString, WatchValue>& values) const
{
    return execution::evaluate(syntax_, values);
}

void setWatchBinding(QHash<QString, WatchValue>& bindings, const QString& name, WatchValue value)
{
    if (value.kind == "collection")
        bindings.insert(name + ".Count", {"integer", value.text});
    bindings.insert(name, std::move(value));
}

BreakpointRule decodeBreakpoint(const QJsonObject& payload)
{
    const auto hits = payload["hits"].toInteger();
    return {payload["enabled"].toBool(true), payload["logpoint"].toBool(), payload["condition"].toString(),
        payload["message"].toString(), hits >= 1 && hits <= 1000000000 ? static_cast<int>(hits) : 0,
        payload["every"].toBool()};
}

QJsonObject encodeBreakpoint(const QString& document, const QString& block, const BreakpointRule& rule)
{
    QJsonObject result{{"document", document}, {"block", block}};
    if (!rule.enabled)
        result["enabled"] = false;
    if (rule.logpoint) {
        result["logpoint"] = true;
        result["message"] = rule.message;
    }
    if (!rule.condition.isEmpty())
        result["condition"] = rule.condition;
    if (rule.hits) {
        result["hits"] = rule.hits;
        if (rule.every)
            result["every"] = true;
    }
    return result;
}

} // namespace flow::execution
