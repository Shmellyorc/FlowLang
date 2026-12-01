#pragma once

#include <QApplication>
#include <QColor>

namespace flow::studio {

enum class Theme { Dark, Light };
enum class ExpressionDisplay { Full, Compact };

struct EditorPreferences {
    ExpressionDisplay expressionDisplay = ExpressionDisplay::Full;
    int textSize = 13;
    bool signatureHints = true;

    bool operator==(const EditorPreferences&) const = default;
};

struct StudioColors {
    QColor chrome;
    QColor surface;
    QColor canvas;
    QColor raised;
    QColor field;
    QColor border;
    QColor line;
    QColor text;
    QColor muted;
    QColor accent;
    QColor activeTab;
    QColor activeTabText;
    QColor selection;
    QColor declaration;
    QColor declarationHeader;
    QColor declarationBorder;
    QColor condition;
    QColor conditionBorder;
    QColor conditionSelected;
    QColor action;
    QColor comment;
    QColor commentBorder;
    QColor codeString;
    QColor codeBoolean;
};

const StudioColors& colors(Theme theme);
void applyTheme(QApplication& app, Theme theme);

} // namespace flow::studio
