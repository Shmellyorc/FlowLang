#include "studio/theme.h"
#include "studio/icons.h"
#include "studio/localization.h"

#include <QFont>
#include <QDialogButtonBox>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QProxyStyle>
#include <QStyleOption>

#include <optional>

namespace flow::studio {
namespace {

std::optional<Icon> standardGlyph(QStyle::StandardPixmap item)
{
    switch (item) {
    case QStyle::SP_DialogOkButton:
    case QStyle::SP_DialogApplyButton:
    case QStyle::SP_DialogYesButton:
    case QStyle::SP_DialogYesToAllButton: return Icon::Boolean;
    case QStyle::SP_DialogCancelButton:
    case QStyle::SP_DialogCloseButton:
    case QStyle::SP_DialogNoButton:
    case QStyle::SP_DialogNoToAllButton:
    case QStyle::SP_TitleBarCloseButton:
    case QStyle::SP_DockWidgetCloseButton:
    case QStyle::SP_LineEditClearButton: return Icon::Close;
    case QStyle::SP_DialogOpenButton:
    case QStyle::SP_DirIcon:
    case QStyle::SP_DirOpenIcon:
    case QStyle::SP_DirClosedIcon:
    case QStyle::SP_DirHomeIcon: return Icon::Folder;
    case QStyle::SP_DialogSaveButton:
    case QStyle::SP_DialogSaveAllButton: return Icon::Save;
    case QStyle::SP_DialogResetButton:
    case QStyle::SP_RestoreDefaultsButton: return Icon::Undo;
    case QStyle::SP_DialogRetryButton: return Icon::Redo;
    case QStyle::SP_DialogAbortButton:
    case QStyle::SP_DialogDiscardButton:
    case QStyle::SP_TrashIcon: return Icon::Stop;
    case QStyle::SP_DialogHelpButton:
    case QStyle::SP_TitleBarContextHelpButton:
    case QStyle::SP_MessageBoxQuestion: return Icon::Help;
    case QStyle::SP_MessageBoxInformation:
    case QStyle::SP_DialogIgnoreButton:
    case QStyle::SP_FileDialogInfoView: return Icon::Info;
    case QStyle::SP_MessageBoxWarning:
    case QStyle::SP_MessageBoxCritical: return Icon::Warning;
    case QStyle::SP_TitleBarNormalButton: return Icon::Float;
    case QStyle::SP_TitleBarMinButton: return Icon::Minimize;
    case QStyle::SP_TitleBarMaxButton: return Icon::Maximize;
    case QStyle::SP_TitleBarMenuButton: return Icon::Brand;
    case QStyle::SP_FileIcon:
    case QStyle::SP_FileLinkIcon: return Icon::File;
    case QStyle::SP_FileDialogNewFolder: return Icon::Add;
    case QStyle::SP_FileDialogListView:
    case QStyle::SP_FileDialogDetailedView:
    case QStyle::SP_FileDialogContentsView: return Icon::Panels;
    case QStyle::SP_ArrowUp:
    case QStyle::SP_FileDialogToParent:
    case QStyle::SP_TitleBarUnshadeButton: return Icon::ChevronUp;
    case QStyle::SP_ArrowDown:
    case QStyle::SP_TitleBarShadeButton: return Icon::ChevronDown;
    case QStyle::SP_ArrowLeft:
    case QStyle::SP_ArrowBack:
    case QStyle::SP_FileDialogBack:
    case QStyle::SP_FileDialogStart: return Icon::ChevronLeft;
    case QStyle::SP_ArrowRight:
    case QStyle::SP_ArrowForward:
    case QStyle::SP_FileDialogEnd: return Icon::Chevron;
    default: return std::nullopt;
    }
}

class StudioStyle final : public QProxyStyle {
public:
    StudioStyle() : QProxyStyle(QStringLiteral("Fusion")) {}

    QIcon standardIcon(StandardPixmap item, const QStyleOption* option, const QWidget* widget) const override
    {
        const auto glyph = standardGlyph(item);
        return glyph ? icon(*glyph) : QProxyStyle::standardIcon(item, option, widget);
    }

    QPixmap standardPixmap(StandardPixmap item, const QStyleOption* option, const QWidget* widget) const override
    {
        if (const auto glyph = standardGlyph(item)) {
            const bool message = item == SP_MessageBoxInformation || item == SP_MessageBoxWarning ||
                item == SP_MessageBoxCritical || item == SP_MessageBoxQuestion;
            const int size = pixelMetric(message ? PM_MessageBoxIconSize : PM_SmallIconSize, option, widget);
            return icon(*glyph).pixmap(QSize(size, size));
        }
        return QProxyStyle::standardPixmap(item, option, widget);
    }

    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* data) const override
    {
        if (hint == SH_DialogButtonBox_ButtonsHaveIcons)
            return 1;
        if (hint == SH_DialogButtonLayout && qobject_cast<const QDialogButtonBox*>(widget))
            return QDialogButtonBox::GnomeLayout;
        return QProxyStyle::styleHint(hint, option, widget, data);
    }

    QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& contents,
                           const QWidget* widget) const override
    {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        if (type != CT_MenuItem || !item)
            return QProxyStyle::sizeFromContents(type, option, contents, widget);
        if (item->menuItemType == QStyleOptionMenuItem::Separator && item->text.isEmpty())
            return {gutterWidth + endWidth, 9};
        if (item->menuItemType == QStyleOptionMenuItem::Scroller || item->menuItemType == QStyleOptionMenuItem::TearOff)
            return QProxyStyle::sizeFromContents(type, option, contents, widget);
        const int nameWidth = item->fontMetrics.size(Qt::TextShowMnemonic, item->text.section(u'\t', 0, 0)).width();
        const int shortcutWidth = item->fontMetrics.horizontalAdvance(item->text.section(u'\t', 1));
        const int reserved = qMax(shortcutWidth, item->reservedShortcutWidth);
        return {gutterWidth + nameWidth + (reserved ? reserved + 20 : 0) + endWidth,
            qMax(28, item->fontMetrics.height() + 10)};
    }

    int pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const override
    {
        if (qobject_cast<const QMenu*>(widget)) {
            if (metric == PM_MenuPanelWidth)
                return 1;
            if (metric == PM_MenuHMargin || metric == PM_MenuVMargin)
                return 4;
        }
        return QProxyStyle::pixelMetric(metric, option, widget);
    }

    void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter,
                     const QWidget* widget) const override
    {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        if (element != CE_MenuItem || !item || item->menuItemType == QStyleOptionMenuItem::Scroller ||
            item->menuItemType == QStyleOptionMenuItem::TearOff) {
            QProxyStyle::drawControl(element, option, painter, widget);
            return;
        }
        const auto row = item->rect;
        const bool enabled = item->state.testFlag(State_Enabled);
        const bool selected = enabled && item->state.testFlag(State_Selected);
        const auto group = enabled ? QPalette::Active : QPalette::Disabled;
        const auto ink = item->palette.color(group, selected ? QPalette::HighlightedText : QPalette::WindowText);
        const auto visual = [&](QRect rect) { return visualRect(item->direction, row, rect); };
        QRect advance = row.adjusted(gutterWidth, 0, -endWidth, 0);
        painter->save();
        if (item->menuItemType == QStyleOptionMenuItem::Separator && item->text.isEmpty()) {
            painter->setPen(item->palette.color(QPalette::Dark));
            const auto line = visual(row.adjusted(gutterWidth, 0, -7, 0));
            painter->drawLine(line.left(), row.center().y(), line.right(), row.center().y());
            painter->restore();
            return;
        }

        if (selected)
            painter->fillRect(row, item->palette.brush(QPalette::Highlight));
        auto font = item->font;
        if (item->menuItemType == QStyleOptionMenuItem::DefaultItem || item->menuItemType == QStyleOptionMenuItem::Separator)
            font.setBold(true);
        painter->setFont(font);
        painter->setPen(ink);
        const int mnemonic = styleHint(SH_UnderlineShortcut, option, widget, nullptr) ? Qt::TextShowMnemonic : Qt::TextHideMnemonic;
        const auto leading = item->direction == Qt::RightToLeft ? Qt::AlignRight : Qt::AlignLeft;
        const auto trailing = item->direction == Qt::RightToLeft ? Qt::AlignLeft : Qt::AlignRight;
        const auto shortcut = item->text.section(u'\t', 1);
        if (!shortcut.isEmpty())
            painter->drawText(visual(advance), trailing | Qt::AlignVCenter | Qt::TextSingleLine, shortcut);
        if (item->reservedShortcutWidth > 0)
            advance.adjust(0, 0, -item->reservedShortcutWidth - 14, 0);
        painter->drawText(visual(advance), leading | Qt::AlignVCenter | Qt::TextSingleLine | mnemonic, item->text.section(u'\t', 0, 0));

        const QRect iconRect(row.left() + (gutterWidth - 16) / 2, row.top() + (row.height() - 16) / 2, 16, 16);
        if (item->checked && item->checkType == QStyleOptionMenuItem::Exclusive) {
            painter->setBrush(ink);
            painter->setPen(Qt::NoPen);
            painter->drawEllipse(visual(iconRect).center(), 3, 3);
        } else if (item->checked) {
            paintIcon(*painter, visual(iconRect), Icon::Boolean, ink);
        } else if (!item->icon.isNull()) {
            item->icon.paint(painter, visual(iconRect), Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
        }
        if (item->menuItemType == QStyleOptionMenuItem::SubMenu) {
            const QRect arrow(row.right() - 16, row.top() + (row.height() - 14) / 2, 14, 14);
            paintIcon(*painter, visual(arrow), item->direction == Qt::RightToLeft ? Icon::ChevronLeft : Icon::Chevron, ink);
        }
        painter->restore();
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                       const QWidget* widget) const override
    {
        Icon glyph;
        switch (element) {
        case PE_PanelMenu:
            painter->fillRect(option->rect, option->palette.brush(QPalette::Window));
            painter->save();
            painter->setPen(option->palette.color(QPalette::Mid));
            painter->drawRect(option->rect.adjusted(0, 0, -1, -1));
            painter->restore();
            return;
        case PE_IndicatorArrowLeft: glyph = Icon::ChevronLeft; break;
        case PE_IndicatorArrowRight: glyph = Icon::Chevron; break;
        case PE_IndicatorArrowUp:
        case PE_IndicatorSpinUp: glyph = Icon::ChevronUp; break;
        case PE_IndicatorArrowDown:
        case PE_IndicatorSpinDown: glyph = Icon::ChevronDown; break;
        default:
            QProxyStyle::drawPrimitive(element, option, painter, widget);
            return;
        }
        const auto group = option->state.testFlag(State_Enabled) ? QPalette::Active : QPalette::Disabled;
        const auto role = option->state.testFlag(State_Selected) ? QPalette::HighlightedText : QPalette::ButtonText;
        const qreal size = qMin(15, qMin(option->rect.width(), option->rect.height()));
        const auto center = QRectF(option->rect).center();
        paintIcon(*painter, QRectF(center - QPointF(size / 2, size / 2), QSizeF(size, size)), glyph,
            option->palette.color(group, role));
    }

private:
    static constexpr int gutterWidth = 32;
    static constexpr int endWidth = 22;
};

} // namespace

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
    ensureStudioResources();
    if (!app.property("flowStudioStyle").toBool()) {
        app.setStyle(new StudioStyle);
        app.setProperty("flowStudioStyle", true);
    }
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
        QMenuBar::item:selected { background: @selection; }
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
        QToolButton#inspectorGroupTitle { background: @raised; border: 1px solid @border;
            border-radius: 5px; font-weight: 700; padding: 5px 8px; }
        QLabel#targetValue { background: @field; border: 1px solid @border; border-radius: 5px;
            padding: 3px 10px; }
        QLineEdit, QComboBox, QPlainTextEdit { background: @field; border: 1px solid @border;
            border-radius: 5px; padding: 4px 6px; selection-background-color: @selection; }
        QLineEdit:focus, QComboBox:focus, QPlainTextEdit#inlineOperand:focus { border-color: @accent; }
        QComboBox { padding-right: 30px; }
        QComboBox::drop-down { subcontrol-origin: padding; subcontrol-position: top right;
            width: 26px; border: none; border-left: 1px solid @border;
            border-top-right-radius: 5px; border-bottom-right-radius: 5px; background: @raised; }
        QComboBox::down-arrow { image: url(:/studio/chevron-@iconTheme.png); width: 15px; height: 15px; }
        QComboBox::drop-down:hover { background: @selection; }
        QComboBox::drop-down:disabled { background: @field; }
        QSpinBox, QDoubleSpinBox { background: @field; border: 1px solid @border;
            border-radius: 5px; padding: 2px 19px 2px 6px; min-height: 22px;
            selection-background-color: @selection; }
        QSpinBox:focus, QDoubleSpinBox:focus { border-color: @accent; }
        QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-origin: padding;
            subcontrol-position: top right; width: 17px; border-left: 1px solid @border;
            border-bottom: 1px solid @border; border-top-right-radius: 4px; background: @raised; }
        QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-origin: padding;
            subcontrol-position: bottom right; width: 17px; border-left: 1px solid @border;
            border-bottom-right-radius: 4px; background: @raised; }
        QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover,
        QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover { background: @selection; }
        QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {
            image: url(:/studio/step-up-@iconTheme.png); width: 10px; height: 8px; }
        QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {
            image: url(:/studio/step-down-@iconTheme.png); width: 10px; height: 8px; }
        QSpinBox:disabled, QDoubleSpinBox:disabled { color: @muted; }

        QDialog QPushButton { min-height: 28px; }
        QDialog QDialogButtonBox QPushButton { min-width: 78px; min-height: 28px; }
        QDialogButtonBox[studioActionBox="true"] { border-top: 1px solid @border; }
        QDialog[studioDialog="true"] { background: @surface; border: 1px solid @border; border-radius: 7px; }
        QWidget#atlasSlicingPanel { background: @surface; border: 1px solid @border; border-radius: 6px; }
        QLabel#atlasSlicingTitle { background: @raised; border-bottom: 1px solid @border;
            border-top-left-radius: 5px; border-top-right-radius: 5px; padding: 6px 9px; font-weight: 700; }
        QWidget#studioDialogTitlebar { background: @raised; border-bottom: 1px solid @border;
            border-top-left-radius: 7px; border-top-right-radius: 7px; }
        QLabel#studioDialogTitle { font-size: 19px; font-weight: 700; }
        QLabel#addTableFieldLabel { font-weight: 600; }
        QLabel#addTableTypeHint { color: @muted; }
        QWidget#studioDialogFooter { border-top: 1px solid @border; }
        QLineEdit#dataTableName, QComboBox#dataTableKind { min-height: 30px; }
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
    style.replace("@iconTheme", theme == Theme::Dark ? "dark" : "light");
    app.setStyleSheet(style);
}

} // namespace flow::studio
