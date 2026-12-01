#pragma once

#include "compiler/analysis.h"
#include "studio/expressionedit.h"
#include "studio/theme.h"

#include <functional>

class QPainter;

namespace flow::studio {

struct ExpressionOperator {
    const char* token;
    const char* label;
    const char* initial;
};
std::span<const ExpressionOperator> expressionOperators();
QString expressionWithOperator(QStringView token, const QString& current);

// A null painter measures the same layout used for painting.
QSize layoutExpressionPreview(QPainter* painter, QPoint origin, int width, const QFont& font,
                              const QString& expression, Theme theme, ExpressionDisplay display,
                              ArgumentHints hints = ArgumentHints::Off, const ExpressionArgumentHints* arguments = nullptr);

void editInlineExpression(QWidget* parent, QPoint anchor, Theme theme, QString expression,
                          QStringList choices, std::vector<CallChoices> calls,
                          std::function<void(const QString&)> commit, EditorPreferences preferences = {});

} // namespace flow::studio
