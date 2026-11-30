#include "studio/theme.h"

#include <QFont>
#include <QPalette>

namespace flow::studio {

const StudioColors& colors(Theme theme)
{
    static const StudioColors dark{
        QColor("#0c1019"), QColor("#121722"), QColor("#0d111b"), QColor("#1b2232"),
        QColor("#101520"), QColor("#465372"), QColor("#2e394f"), QColor("#f3f4fa"),
        QColor("#aab4c9"), QColor("#a16aff"), QColor("#4a238b"), Qt::white,
        QColor("#3c2869"), QColor("#1c1932"), QColor("#382361"), QColor("#6241a0"),
        QColor("#0b263b"), QColor("#17678d"), QColor("#3accff"), QColor("#131925"),
        QColor("#ffd947"), QColor("#e8bd2c"), QColor("#ff8280"), QColor("#db89ff")
    };
    static const StudioColors light{
        QColor("#e2e8f4"), QColor("#f1f4fa"), QColor("#fcfdff"), QColor("#e1e8f4"),
        QColor("#fafcff"), QColor("#9aabc8"), QColor("#c3cde0"), QColor("#182234"),
        QColor("#4d5b73"), QColor("#7541c5"), QColor("#dcc4fd"), QColor("#2e174c"),
        QColor("#e5d9fa"), QColor("#f5effd"), QColor("#e9dafb"), QColor("#ad83df"),
        QColor("#d8efff"), QColor("#67a8ce"), QColor("#136eae"), QColor("#f5f8fc"),
        QColor("#ffe88b"), QColor("#e9bc26"), QColor("#a8212b"), QColor("#6b24a6")
    };
    return theme == Theme::Dark ? dark : light;
}

void applyTheme(QApplication& app, Theme theme)
{
    const auto& c = colors(theme);
    QPalette palette;
    palette.setColor(QPalette::Window, c.surface);
    palette.setColor(QPalette::WindowText, c.text);
    palette.setColor(QPalette::Base, c.canvas);
    palette.setColor(QPalette::AlternateBase, c.surface);
    palette.setColor(QPalette::Text, c.text);
    palette.setColor(QPalette::PlaceholderText, c.muted);
    palette.setColor(QPalette::Button, c.raised);
    palette.setColor(QPalette::ButtonText, c.text);
    palette.setColor(QPalette::BrightText, c.codeString);
    palette.setColor(QPalette::Highlight, c.selection);
    palette.setColor(QPalette::HighlightedText, c.text);
    palette.setColor(QPalette::ToolTipBase, c.raised);
    palette.setColor(QPalette::ToolTipText, c.text);
    palette.setColor(QPalette::Link, c.conditionSelected);
    palette.setColor(QPalette::Light, c.border);
    palette.setColor(QPalette::Midlight, c.border);
    palette.setColor(QPalette::Mid, c.border);
    palette.setColor(QPalette::Dark, c.line);
    palette.setColor(QPalette::Disabled, QPalette::Text, c.muted);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, c.muted);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, c.muted);
    app.setPalette(palette);
    QFont font = app.font();
    if (font.pixelSize() != 14) {
        font.setPixelSize(14);
        app.setFont(font);
    }

    auto style = QStringLiteral(R"(
        QMainWindow { background: @chrome; }
        QMainWindow::separator { background: @chrome; width: 5px; height: 5px; }
        QMainWindow::separator:hover { background: @accent; }
        QWidget#studioMenuChrome { background: @chrome; border-bottom: 1px solid @line; }
        QMenuBar { background: @chrome; border-bottom: 1px solid @line; padding: 1px 3px; }
        QMenuBar::item { padding: 5px 10px; background: transparent; }
        QMenuBar::item:selected, QMenu::item:selected { background: @selection; }
        QMenu { background: @surface; border: 1px solid @border; padding: 4px; }
        QMenu::item { padding: 5px 22px 5px 9px; }
        QMenu::separator { height: 1px; margin: 3px 5px; background: @line; }
        QLabel#studioBrand { font-size: 15px; font-weight: 700; padding: 0 14px 0 4px; }
        QToolBar#mainToolbar { background: @surface; border: 0; border-bottom: 1px solid @border;
            spacing: 4px; padding: 3px 6px; }
        QToolBar#mainToolbar::separator { width: 1px; background: @line; margin: 4px 5px; }
        QToolButton { border: 1px solid transparent; border-radius: 5px; padding: 3px; }
        QToolBar#mainToolbar QToolButton { padding: 5px 7px; }
        QToolButton:hover { background: @raised; border-color: @border; }
        QToolButton:pressed, QToolButton:checked { background: @selection; }
        QDockWidget { border: 1px solid @border; }
        QWidget#dockHeader { background: @raised; border: 1px solid @border;
            border-top-left-radius: 6px; border-top-right-radius: 6px; }
        QLabel#dockTitle { font-weight: 700; }
        QWidget#panelBody { background: @surface; border: 1px solid @border; }
        QTabWidget::pane { background: @canvas; border: 1px solid @border;
            border-radius: 6px; top: -1px; }
        QTabBar { background: @chrome; }
        QTabBar::tab { min-width: 82px; padding: 7px 12px; margin-right: 3px;
            border: 1px solid @border; border-top-left-radius: 6px; border-top-right-radius: 6px;
            background: @raised; color: @text; }
        QTabBar::tab:selected { color: @tabText; background: @activeTab;
            border-color: @accent; border-bottom: 2px solid @accent; font-weight: 600; }
        QTabBar::tab:!selected:hover { background: @selection; }
        QToolButton#sourceTabClose { padding: 0; border: 1px solid @border; border-radius: 5px;
            background: @field; }
        QToolButton#sourceTabClose:hover { background: @selection; border-color: @accent; }
        QTreeWidget#projectExplorer, QTreeWidget#blockLibrary, QListWidget#problems {
            border: none; background: @surface; outline: 0; }
        QTreeWidget#projectExplorer::item, QTreeWidget#blockLibrary::item, QListWidget#problems::item {
            min-height: 24px; padding: 0 5px; border-radius: 4px; }
        QTreeWidget#projectExplorer::item:hover, QTreeWidget#blockLibrary::item:hover { background: @raised; }
        QTreeWidget#projectExplorer::item:selected, QTreeWidget#blockLibrary::item:selected,
        QListWidget#problems::item:selected { background: @selection; color: @text; }
        QTreeWidget#eventSheet { background: @canvas; border: 0; outline: 0; }
        QWidget#sheetPage { background: @canvas; }
        QLabel#inspectorBlock { font-size: 14px; font-weight: 700; }
        QLabel#inspectorMeta, QLabel#inspectorId, QLabel#targetLabel, QLabel#studioVersion {
            color: @muted; }
        QLabel#inspectorGroupTitle { background: @raised; border: 1px solid @border;
            border-radius: 5px; font-weight: 700; padding: 5px 8px; }
        QLabel#targetValue { background: @field; border: 1px solid @border; border-radius: 5px;
            padding: 3px 10px; }
        QLineEdit, QComboBox, QPlainTextEdit { background: @field; border: 1px solid @border;
            border-radius: 5px; padding: 4px 6px; selection-background-color: @selection; }
        QLineEdit:focus, QComboBox:focus { border-color: @accent; }
        QComboBox::drop-down { width: 21px; border: none; }
        QComboBox::down-arrow { image: none; }
        QPushButton { min-height: 22px; padding: 3px 8px; background: @raised;
            border: 1px solid @border; border-radius: 5px; }
        QPushButton:hover { background: @selection; border-color: @accent; }
        QPushButton:pressed { background: @activeTab; color: @tabText; }
        QPushButton:disabled { color: @muted; }
        QScrollBar:vertical { background: @field; width: 10px; margin: 0; }
        QScrollBar::handle:vertical { background: @border; min-height: 22px; margin: 1px 2px; border-radius: 3px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
        QStatusBar { background: @chrome; border-top: 1px solid @line; }
        QStatusBar::item { border: none; }
    )");

    const std::pair<const char*, QColor> substitutions[] = {
        {"@activeTab", c.activeTab}, {"@tabText", c.activeTabText}, {"@selection", c.selection},
        {"@chrome", c.chrome}, {"@surface", c.surface}, {"@canvas", c.canvas}, {"@raised", c.raised},
        {"@field", c.field}, {"@border", c.border}, {"@line", c.line}, {"@text", c.text},
        {"@muted", c.muted}, {"@accent", c.accent}
    };
    for (const auto& [token, color] : substitutions)
        style.replace(QString::fromLatin1(token), color.name());
    app.setStyleSheet(style);
}

} // namespace flow::studio
