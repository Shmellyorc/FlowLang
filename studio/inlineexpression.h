#pragma once

#include "studio/expressionedit.h"
#include "studio/theme.h"

#include <functional>

namespace flow::studio {

void editInlineExpression(QWidget* parent, QPoint anchor, Theme theme, QString expression,
                          QStringList choices, std::vector<CallChoices> calls,
                          std::function<void(const QString&)> commit);

} // namespace flow::studio
