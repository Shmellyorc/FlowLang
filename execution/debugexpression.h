#pragma once

#include "compiler/expression.h"

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>

#include <memory>

namespace flow::execution {

struct WatchValue {
    QString kind;
    QString text;
    bool truncated = false;
};

using Evaluation = std::expected<WatchValue, QString>;

class DebugExpression {
public:
    static std::expected<DebugExpression, QString> parse(const QString& expression);
    Evaluation evaluate(const QHash<QString, WatchValue>& values) const;
    const QSet<QString>& names() const { return names_; }

private:
    DebugExpression(std::shared_ptr<const std::string> source, Syntax syntax, QSet<QString> names)
        : source_(std::move(source)), syntax_(std::move(syntax)), names_(std::move(names)) {}

    std::shared_ptr<const std::string> source_;
    Syntax syntax_;
    QSet<QString> names_;
};

WatchValue fromVariable(const QJsonObject& value);
QString displayed(const WatchValue& value);
void setWatchBinding(QHash<QString, WatchValue>& bindings, const QString& name, WatchValue value);

struct BreakpointRule {
    bool enabled = true;
    bool logpoint = false;
    QString condition;
    QString message;
    int hits = 0;
    bool every = false;

    bool operator==(const BreakpointRule&) const = default;
};

BreakpointRule decodeBreakpoint(const QJsonObject& payload);
QJsonObject encodeBreakpoint(const QString& document, const QString& block, const BreakpointRule& rule);

} // namespace flow::execution
