#include "studio/sheet.h"

#include <QFileInfo>

#include "compiler/analysis.h"
#include "document/storage.h"
#include "studio/icons.h"
#include "studio/catalog.h"
#include "studio/inlineexpression.h"

#include <QApplication>
#include <QClipboard>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFontDatabase>
#include <QMimeData>
#include <QPaintEvent>
#include <QHeaderView>
#include <QHash>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <ranges>
#include <set>

namespace flow::studio {
namespace {

QString display(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

std::vector<Block>* siblingsFor(std::vector<Block>& blocks, const std::string& id)
{
    for (auto& block : blocks) {
        if (block.id == id)
            return &blocks;
        if (auto* conditions = siblingsFor(block.conditions, id))
            return conditions;
        if (auto* siblings = siblingsFor(block.children, id))
            return siblings;
    }
    return nullptr;
}

template<class Blocks>
auto selectedEvent(Blocks& blocks, const std::string& id) -> decltype(&blocks.front())
{
    for (auto& block : blocks) {
        const auto matches = [&id](const Block& candidate) { return candidate.id == id; };
        if (isEvent(block) && (block.id == id ||
            std::ranges::any_of(block.conditions, matches) ||
            std::ranges::any_of(block.children, [&id](const Block& child) { return isAction(child) && child.id == id; }))) {
            return &block;
        }
        if (auto* event = selectedEvent(block.children, id))
            return event;
    }
    return nullptr;
}


bool isAlternative(const Block& block)
{
    return std::holds_alternative<ElseIf>(block.content) || std::holds_alternative<Else>(block.content);
}

Block newLibraryBlock(std::string id, BlockContent content)
{
    Block block{std::move(id), std::move(content), {}};
    if (std::holds_alternative<Scene>(block.content)) {
        block.children = {{block.id + "-enter", ScenePhase::Enter, {}},
            {block.id + "-update", ScenePhase::Update, {}}, {block.id + "-exit", ScenePhase::Exit, {}}};
    }
    return block;
}

std::vector<storage::ClipboardBlock> selectedBlocks(const Document& document, const std::vector<std::string>& ids,
                                                    bool includeAlternatives)
{
    std::vector<storage::ClipboardBlock> result;
    const auto visit = [&](const auto& self, const std::vector<Block>& siblings, bool condition) -> void {
        bool copyAlternatives = false;
        for (const auto& block : siblings) {
            const bool selected = std::ranges::find(ids, block.id) != ids.end();
            const bool follows = copyAlternatives && isAlternative(block);
            if (selected || follows) {
                result.push_back({block, condition});
                copyAlternatives = includeAlternatives && (follows || startsBranch(block));
            } else {
                copyAlternatives = false;
                self(self, block.conditions, true);
                self(self, block.children, false);
            }
        }
    };
    visit(visit, document.blocks, false);
    return result;
}

void assignNewIds(Block& block)
{
    block.id = storage::newId();
    for (auto& condition : block.conditions)
        assignNewIds(condition);
    for (auto& child : block.children)
        assignNewIds(child);
}

std::string* bindingName(Block& block)
{
    if (auto* global = std::get_if<Global>(&block.content)) return &global->name;
    if (auto* local = std::get_if<Local>(&block.content)) return &local->declaration.name;
    if (auto* record = std::get_if<Record>(&block.content)) return &record->name;
    if (auto* enumeration = std::get_if<Enum>(&block.content)) return &enumeration->name;
    if (auto* routine = std::get_if<Routine>(&block.content)) return &routine->name;
    return nullptr;
}

void distinctName(Block& block, std::vector<Block>& siblings)
{
    auto* name = bindingName(block);
    if (!name)
        return;
    const auto* routine = std::get_if<Routine>(&block.content);
    const auto used = [&](const std::string& proposed) {
        return std::ranges::any_of(siblings, [&](Block& sibling) {
            if (routine) {
                const auto* other = std::get_if<Routine>(&sibling.content);
                if (other && other->owner != routine->owner)
                    return false;
            }
            const auto* existing = bindingName(sibling);
            return existing && *existing == proposed;
        });
    };
    if (!used(*name))
        return;
    const auto stem = *name + "_copy";
    auto candidate = stem;
    for (int number = 2; used(candidate); ++number)
        candidate = stem + std::to_string(number);
    *name = std::move(candidate);
}


enum CellRole {
    KindRole = Qt::UserRole + 1, LabelRole, CodeRole, GlyphRole, EventNumberRole,
    AddActionTargetRole, InitializerRole, EmptyInitializerRole, OperandRole, BreakpointRole, ExecutionRole, TypeMemberOwnerRole, TypeMemberNameRole, SceneParameterRole, AccentRole, TrailingOperandsRole, DiagnosticRole, DiagnosticExpressionRole,
    DisabledRole, CallDestinationRole, CallDeclaresResultRole, ExecutionBreakpointRole, MutedBreakpointRole, LogpointRole
};

template<class Content> auto expressionOperand(Content& content)
{
    using String = std::conditional_t<std::is_const_v<Content>, const std::string, std::string>;
    return std::visit([](auto& item) -> String* {
        using T = std::remove_cvref_t<decltype(item)>;
        if constexpr (std::is_same_v<T, Local>) return &item.declaration.initializer;
        else if constexpr (std::is_same_v<T, Global>) return &item.initializer;
        else if constexpr (std::is_same_v<T, ConsolePrint>) return &item.argument;
        else if constexpr (std::is_same_v<T, Assertion>) return &item.actual;
        else if constexpr (std::is_same_v<T, CollectionUpdate>) return collectionUsesValue(item.operation) ? &item.value : nullptr;
        else if constexpr (std::is_same_v<T, SetVariable>) return item.operation != AssignmentOperation::Toggle &&
            item.operation != AssignmentOperation::Reset ? &item.value : nullptr;
        else if constexpr (std::is_same_v<T, SetGlobal> || std::is_same_v<T, Return> ||
            std::is_same_v<T, Unwrap> || std::is_same_v<T, PopScene>) return &item.value;
        else if constexpr (std::is_same_v<T, SceneTimer>) return &item.seconds;
        else if constexpr (std::is_same_v<T, While> || std::is_same_v<T, If> || std::is_same_v<T, ElseIf>) return &item.test;
        else if constexpr (std::is_same_v<T, EventAction>) return &item.key;
        else if constexpr (std::is_same_v<T, Match>) return &item.subject;
        else if constexpr (std::is_same_v<T, ForEach>) return &item.collection;
        else if constexpr (std::is_same_v<T, Compare>) return &item.left;
        else if constexpr (std::is_same_v<T, Repeat>) return &item.count;
        else if constexpr (std::is_same_v<T, ForRange>) return &item.start;
        else return nullptr;
    }, content);
}

enum class CellKind { Empty, Comment, Declaration, Event, Action, AddAction };

constexpr int eventIndent = 34;

void formatCell(QTreeWidgetItem& item, int column, CellKind kind, Icon glyph,
                const QString& label, const QString& code = {})
{
    item.setData(column, KindRole, static_cast<int>(kind));
    item.setData(column, LabelRole, label);
    item.setData(column, CodeRole, code);
    item.setData(column, GlyphRole, static_cast<int>(glyph));
    item.setToolTip(column, item.text(column));
}

class SheetDelegate final : public QStyledItemDelegate {
public:
    SheetDelegate(QTreeWidget& tree, const Theme& theme, const EditorPreferences& preferences,
                  const ArgumentHints& argumentHints, const std::shared_ptr<const ExpressionArgumentHints>& expressionHints)
        : QStyledItemDelegate(&tree), tree_(tree), theme_(theme), preferences_(preferences),
          argumentHints_(argumentHints), expressionHints_(expressionHints)
    {
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const auto kind = static_cast<CellKind>(index.data(KindRole).toInt());
        const int height = baseHeight(kind);
        int depth = tree_.rootIsDecorated() ? 1 : 0;
        for (auto parent = index.parent(); parent.isValid(); parent = parent.parent())
            ++depth;
        const int width = tree_.viewport()->width() - depth * tree_.indentation() - 5;
        auto font = option.font;
        font.setBold(kind == CellKind::Comment || kind == CellKind::Event);
        const int occupied = layoutOperands(nullptr, index, QPoint(), width, prefixWidth(index, font), height - 4);
        return {QStyledItemDelegate::sizeHint(option, index).width(), qMax(height, occupied + 4)};
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const auto kind = static_cast<CellKind>(index.data(KindRole).toInt());
        if (kind == CellKind::Empty)
            return;
        const auto& c = colors(theme_);
        if (kind == CellKind::AddAction) {
            painter->save();
            painter->setPen(c.conditionSelected);
            painter->drawText(option.rect.adjusted(11, 0, 0, 0), Qt::AlignVCenter, index.data(LabelRole).toString());
            painter->restore();
            return;
        }

        const QRect clip = option.rect;
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const QRect box = clip.adjusted(2, 2, -3, -2);
        const QRect firstLine(box.topLeft(), QSize(box.width(), baseHeight(kind) - 4));

        QColor background = c.action;
        QColor border = c.border;
        QColor ink = c.text;
        switch (kind) {
        case CellKind::Comment: background = c.comment; border = c.commentBorder; ink = QColor("#241b08"); break;
        case CellKind::Declaration: background = c.declaration; border = c.declarationBorder; break;
        case CellKind::Event: background = c.condition; border = c.conditionBorder; break;
        case CellKind::Action: break;
        case CellKind::Empty:
        case CellKind::AddAction: return;
        }
        if (selected && kind != CellKind::Comment)
            background = c.selection;
        if (selected)
            border = kind == CellKind::Event ? c.conditionSelected : c.accent;
        if (index.data(DiagnosticRole).isValid())
            border = QColor("#d44b59");
        if (index.data(ExecutionRole).toBool()) {
            background = c.condition;
            border = QColor("#d09221");
            if (index.data(ExecutionBreakpointRole).toBool()) {
                background = theme_ == Theme::Dark ? QColor("#492333") : QColor("#ffdae0");
                border = QColor("#e04b53");
            }
        }

        painter->save();
        if (index.data(DisabledRole).toBool())
            painter->setOpacity(painter->opacity() * 0.52);
        painter->setClipRect(clip);
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(border, selected ? 1.5 : 1.0));
        painter->setBrush(background);
        const QRectF shape = QRectF(box).adjusted(0.5, 0.5, -0.5, -0.5);
        if (kind == CellKind::Declaration)
            painter->drawRect(QRectF(clip.adjusted(2, 0, -3, 0)).adjusted(0.5, 0.5, -0.5, -0.5));
        else
            painter->drawRoundedRect(shape, 5, 5);

        const QColor accent(index.data(AccentRole).toString());
        if (kind == CellKind::Event || accent.isValid()) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(accent.isValid() ? accent : selected ? c.conditionSelected : c.conditionBorder);
            painter->drawRoundedRect(QRectF(shape.left() + 0.5, shape.top() + 2, 3, shape.height() - 4), 1.5, 1.5);
        }

        int left = box.left() + 9;
        const auto drawGlyph = [&](Icon glyph) {
            const QRect badge(left, firstLine.center().y() - 9, 18, 18);
            QColor tint("#3279d4");
            if (glyph == Icon::Text)
                tint = QColor("#872bd7");
            if (glyph == Icon::Compare || glyph == Icon::Boolean)
                tint = QColor("#158c43");
            if (glyph != Icon::Comment && glyph != Icon::Flag) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(tint);
                painter->drawRoundedRect(badge, 4, 4);
            }
            const auto glyphInk = glyph == Icon::Comment ? ink : glyph == Icon::Flag ? c.conditionSelected : QColor(Qt::white);
            paintIcon(*painter, QRectF(badge).adjusted(1, 1, -1, -1), glyph, glyphInk);
            left += 27;
        };
        const bool declaresResult = index.data(CallDeclaresResultRole).toBool();
        if (declaresResult)
            drawGlyph(Icon::Text);
        else if (index.data(GlyphRole).isValid())
            drawGlyph(static_cast<Icon>(index.data(GlyphRole).toInt()));

        auto font = option.font;
        font.setBold(kind == CellKind::Comment || kind == CellKind::Event);
        painter->setFont(font);
        painter->setPen(ink);
        const auto destination = index.data(CallDestinationRole).toString();
        if (!destination.isEmpty()) {
            const QFontMetrics metrics(codeFont());
            const int width = metrics.horizontalAdvance(destination) + 12;
            const QRect field(left, firstLine.center().y() - (metrics.height() + 4) / 2, width, metrics.height() + 4);
            painter->setFont(codeFont());
            if (declaresResult) {
                painter->setPen(c.declarationBorder);
                painter->setBrush(c.declaration);
                painter->drawRoundedRect(field, 4, 4);
            }
            painter->setPen(ink);
            painter->drawText(field.adjusted(6, 0, -6, 0), Qt::AlignVCenter, destination);
            painter->drawText(field.right() + 7, firstLine.center().y() + (metrics.ascent() - metrics.descent()) / 2, "=");
            left += width + metrics.horizontalAdvance('=') + 14;
        }
        if (declaresResult) {
            drawGlyph(Icon::Function);
            painter->setPen(ink);
        }
        painter->setFont(font);
        const auto label = index.data(LabelRole).toString();
        if (!label.isEmpty()) {
            const QRect textRect(left, firstLine.top(), qMax(0, firstLine.right() - left - 6), firstLine.height());
            const QFontMetrics labelMetrics(font);
            painter->drawText(textRect, Qt::AlignVCenter,
                labelMetrics.elidedText(label, Qt::ElideRight, textRect.width()));
            left += labelMetrics.horizontalAdvance(label) + 8;
        }

        const auto code = index.data(CodeRole).toString();
        if (!code.isEmpty() && left < box.right() - 5) {
            const auto value = code.trimmed();
            painter->setFont(codeFont());
            if (value.startsWith('"'))
                painter->setPen(c.codeString);
            else if (value == "true" || value == "false")
                painter->setPen(c.codeBoolean);
            const QRect codeRect(left, firstLine.top(), firstLine.right() - left - 5, firstLine.height());
            painter->drawText(codeRect, Qt::AlignVCenter,
                QFontMetrics(codeFont()).elidedText(code, Qt::ElideRight, codeRect.width()));
            left += QFontMetrics(codeFont()).horizontalAdvance(code) + 9;
        }
        layoutOperands(painter, index, box.topLeft(), box.width(), prefixWidth(index, font), firstLine.height());
        painter->restore();
    }

private:
    QFont codeFont() const
    {
        static const auto normal = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        auto font = normal;
        font.setPixelSize(preferences_.textSize);
        return font;
    }

    int baseHeight(CellKind kind) const
    {
        const auto base = kind == CellKind::Declaration ? 25 : kind == CellKind::Comment ? 34 : 30;
        return qMax(base, QFontMetrics(codeFont()).height() + 12);
    }

    int prefixWidth(const QModelIndex& index, const QFont& labelFont) const
    {
        int width = index.data(GlyphRole).isValid() ? 36 : 9;
        const auto label = index.data(LabelRole).toString();
        const auto code = index.data(CodeRole).toString();
        const auto destination = index.data(CallDestinationRole).toString();
        if (!destination.isEmpty())
            width += QFontMetrics(codeFont()).horizontalAdvance(destination + '=') + 26;
        if (index.data(CallDeclaresResultRole).toBool())
            width += 27;
        if (!label.isEmpty())
            width += QFontMetrics(labelFont).horizontalAdvance(label) + 8;
        if (!code.isEmpty())
            width += QFontMetrics(codeFont()).horizontalAdvance(code) + 9;
        return width;
    }

    int layoutOperands(QPainter* painter, const QModelIndex& index, QPoint origin, int width,
                       int left, int rowHeight) const
    {
        const auto font = codeFont();
        const QFontMetrics metrics(font);
        const auto& palette = colors(theme_);
        const bool full = preferences_.expressionDisplay == ExpressionDisplay::Full;
        const auto trailing = index.data(TrailingOperandsRole).toStringList();
        const auto operand = index.data(OperandRole);
        const auto initializer = index.data(InitializerRole);
        if (width < 25 || (!operand.isValid() && !initializer.isValid() && trailing.isEmpty()))
            return rowHeight;

        int y = 0;
        int used = rowHeight;
        bool lineHasOperand = true;
        const auto wrap = [&] {
            left = qMin(24, width / 5);
            y = used + 2;
            used = y + rowHeight;
            lineHasOperand = false;
        };
        const auto expression = [&](const QString& value) {
            int available = width - left - 5;
            if (full && available < 25) {
                wrap();
                available = width - left - 5;
            }
            auto size = layoutExpressionPreview(nullptr, {}, available, font, value, theme_, preferences_.expressionDisplay,
                    argumentHints_, expressionHints_.get());
            if (full && lineHasOperand && size.height() > rowHeight) {
                wrap();
                available = width - left - 5;
                size = layoutExpressionPreview(nullptr, {}, available, font, value, theme_, preferences_.expressionDisplay,
                    argumentHints_, expressionHints_.get());
            }
            if (painter) {
                const auto start = origin + QPoint(left, y + qMax(0, (rowHeight - size.height()) / 2));
                layoutExpressionPreview(painter, start, available, font, value, theme_, preferences_.expressionDisplay,
                    argumentHints_, expressionHints_.get());
                const auto diagnostic = index.data(DiagnosticExpressionRole);
                if (diagnostic.isValid() && diagnostic.toString() == value && size.width() > 0) {
                    painter->setPen(QPen(QColor("#d44b59"), 2));
                    painter->drawLine(start + QPoint(2, size.height() - 2),
                        start + QPoint(size.width() - 3, size.height() - 2));
                }
            }
            used = qMax(used, y + size.height());
            lineHasOperand = true;
            left += size.width() + 5;
            if (full && size.height() > rowHeight)
                left = width;
        };
        const auto separator = [&](const QString& value) {
            const int length = metrics.horizontalAdvance(value);
            if (full && left + length > width - 5)
                wrap();
            if (painter) {
                painter->setFont(font);
                painter->setPen(palette.muted);
                painter->drawText(QRect(origin + QPoint(left, y), QSize(length, rowHeight)), Qt::AlignVCenter, value);
            }
            left += length;
        };
        if (operand.isValid())
            expression(operand.toString());
        for (qsizetype i = 0; i < trailing.size() && (full || left < width); ++i) {
            if (i % 2 == 0)
                separator(trailing[i]);
            else
                expression(trailing[i]);
        }
        if (initializer.isValid()) {
            if (index.data(EmptyInitializerRole).toBool()) {
                separator(QObject::tr("<empty>"));
            } else {
                separator(QStringLiteral("= "));
                expression(initializer.toString());
            }
        }
        return used;
    }

    const QTreeWidget& tree_;
    const Theme& theme_;
    const EditorPreferences& preferences_;
    const ArgumentHints& argumentHints_;
    const std::shared_ptr<const ExpressionArgumentHints>& expressionHints_;
};

class SheetTree final : public QTreeWidget {
    class Gutter final : public QWidget {
    public:
        Gutter(SheetTree& tree, QWidget& parent) : QWidget(&parent), tree_(tree)
        {
            setObjectName("sheetGutter");
            setAccessibleName(tr("Line numbers and breakpoints"));
        }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            tree_.paintGutter(painter, rect());
        }

        void mousePressEvent(QMouseEvent* event) override
        {
            if (event->button() == Qt::LeftButton &&
                tree_.toggleBreakpointAt(event->position().toPoint().y() - tree_.gutterOffset())) {
                event->accept();
                return;
            }
            QWidget::mousePressEvent(event);
        }

    private:
        SheetTree& tree_;
    };

public:
    SheetTree(const Theme& theme, Sheet& sheet)
        : QTreeWidget(&sheet), theme_(theme), sheet_(sheet), gutter_(new Gutter(*this, sheet))
    {
        connect(verticalScrollBar(), &QScrollBar::valueChanged, gutter_, qOverload<>(&QWidget::update));
        connect(this, &QTreeWidget::itemExpanded, gutter_, qOverload<>(&QWidget::update));
        connect(this, &QTreeWidget::itemCollapsed, gutter_, qOverload<>(&QWidget::update));
        setGutterLineCount(0);
    }

    QWidget* gutterWidget() const { return gutter_; }

    void setGutterLineCount(int count)
    {
        lineCount_ = count;
        const auto metrics = QFontMetrics(font());
        const int digits = qMax(3, int(QString::number(lineCount_).size()));
        const int width = 22 + metrics.horizontalAdvance(QString(digits, QLatin1Char('8')));
        gutter_->setFixedWidth(width);
        gutter_->update();
    }

    void updateGutter() { setGutterLineCount(lineCount_); }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QTreeWidget::resizeEvent(event);
        if (event->oldSize().width() != event->size().width()) {
            setIndentation(qBound(14, viewport()->width() / 18, eventIndent));
            scheduleDelayedItemsLayout();
        }
        gutter_->update();
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->matches(QKeySequence::Copy)) {
            sheet_.copyBlocks();
        } else if (event->matches(QKeySequence::Cut)) {
            sheet_.cutBlocks();
        } else if (event->matches(QKeySequence::Paste)) {
            sheet_.pasteBlocks();
        } else if (event->matches(QKeySequence::Delete) ||
            (event->key() == Qt::Key_Delete && event->modifiers() == Qt::NoModifier)) {
            if (!event->isAutoRepeat())
                sheet_.removeBlock();
        } else {
            QTreeWidget::keyPressEvent(event);
            return;
        }
        event->accept();
    }

    void startDrag(Qt::DropActions) override
    {
        const auto selected = sheet_.selectedId();
        if (selected.empty())
            return;
        auto* drag = new QDrag(this);
        auto* data = new QMimeData;
        data->setData("application/x-flowlang-block", QByteArray::fromStdString(selected));
        drag->setMimeData(data);
        drag->exec(Qt::MoveAction);
        drag->deleteLater();
        mark_ = {};
        viewport()->update();
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if ((event->source() == this && event->mimeData()->hasFormat("application/x-flowlang-block")) || libraryDrag(*event))
            event->acceptProposedAction();
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->source() != this && !libraryDrag(*event))
            return;
        const auto point = event->position().toPoint();
        if (point.y() < 16)
            verticalScrollBar()->setValue(verticalScrollBar()->value() - 12);
        else if (point.y() > viewport()->height() - 16)
            verticalScrollBar()->setValue(verticalScrollBar()->value() + 12);

        const bool incoming = libraryDrag(*event);
        const auto token = incoming ? QString::fromUtf8(event->mimeData()->data(libraryMimeType)) : QString{};
        const auto target = incoming ? libraryDestination(point, token) : destination(point);
        bool allowed = false;
        if (incoming) {
            allowed = sheet_.dropLibrary(token, target.id, target.placement, true);
        } else {
            const auto moved = flow::moveBlock(sheet_.document(),
                event->mimeData()->data("application/x-flowlang-block").toStdString(), target.id, target.placement);
            allowed = moved && *moved != sheet_.document();
        }
        mark_ = allowed ? target.mark : QRect();
        if (!mark_.isNull())
            event->acceptProposedAction();
        else
            event->ignore();
        viewport()->update();
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override
    {
        mark_ = {};
        viewport()->update();
        event->accept();
    }

    void dropEvent(QDropEvent* event) override
    {
        mark_ = {};
        viewport()->update();
        if (libraryDrag(*event)) {
            const auto token = QString::fromUtf8(event->mimeData()->data(libraryMimeType));
            const auto target = libraryDestination(event->position().toPoint(), token);
            if (sheet_.dropLibrary(token, target.id, target.placement, false))
                event->acceptProposedAction();
            return;
        }
        if (event->source() != this)
            return;
        const auto target = destination(event->position().toPoint());
        if (sheet_.dropBlock(event->mimeData()->data("application/x-flowlang-block").toStdString(),
                             target.id, target.placement)) {
            event->setDropAction(Qt::MoveAction);
            event->accept();
        }
    }

    void paintEvent(QPaintEvent* event) override
    {
        QTreeWidget::paintEvent(event);
        if (!mark_.isNull()) {
            QPainter painter(viewport());
            painter.setPen(QPen(colors(theme_).accent, 2));
            if (mark_.height() == 1)
                painter.drawLine(mark_.topLeft(), mark_.topRight());
            else
                painter.drawRoundedRect(mark_.adjusted(1, 1, -1, -1), 4, 4);
        }
    }

    void drawBranches(QPainter* painter, const QRect& rect, const QModelIndex& index) const override
    {
        const auto& c = colors(theme_);
        painter->save();
        const bool addAction = index.data(AddActionTargetRole).isValid();
        painter->fillRect(rect, c.canvas);
        painter->setPen(c.border);
        int x = rect.right() - 8;
        const int mid = rect.center().y();
        for (auto item = index; item.parent().isValid(); item = item.parent()) {
            const bool nextSibling = item.row() + 1 < model()->rowCount(item.parent());
            if (item == index && addAction) {
                if (nextSibling)
                    painter->drawLine(x, rect.top(), x, rect.bottom());
            } else if (item == index) {
                painter->drawLine(x, rect.top(), x, mid);
                painter->drawLine(x, mid, rect.right(), mid);
                if (nextSibling)
                    painter->drawLine(x, mid, x, rect.bottom());
            } else if (nextSibling) {
                painter->drawLine(x, rect.top(), x, rect.bottom());
            }
            x -= indentation();
        }
        if (model()->hasChildren(index)) {
            painter->setRenderHint(QPainter::Antialiasing);
            painter->translate(rect.right() - 7, mid);
            if (isExpanded(index))
                painter->rotate(90);
            painter->setPen(Qt::NoPen);
            painter->setBrush(c.canvas);
            painter->drawEllipse(QPoint(), 6, 6);
            paintIcon(*painter, QRectF(-6, -6, 12, 12), Icon::Chevron, c.text);
        }
        painter->restore();
    }

private:
    int gutterOffset() const
    {
        return viewport()->mapToGlobal(QPoint()).y() - gutter_->mapToGlobal(QPoint()).y();
    }

    bool toggleBreakpointAt(int y)
    {
        const auto block = indexAt(QPoint(viewport()->width() - 8, y)).data(Qt::UserRole).toString();
        if (!sheet_.canBreakAt(block.toStdString()))
            return false;
        sheet_.toggleBreakpoint(block);
        return true;
    }

    void paintGutter(QPainter& painter, const QRect& area) const
    {
        const auto& c = colors(theme_);
        painter.fillRect(area, c.canvas);
        painter.setFont(font());
        const int offset = gutterOffset();
        painter.setClipRect(area.adjusted(0, qMax(0, offset), 0, 0));
        for (auto row = indexAt(QPoint(viewport()->width() - 8, 0)); row.isValid(); row = indexBelow(row)) {
            const auto rect = visualRect(row).translated(0, offset);
            if (rect.top() >= area.height())
                break;
            if (const auto line = row.data(EventNumberRole); line.isValid()) {
                painter.setPen(c.text);
                painter.drawText(QRect(16, rect.top(), area.width() - 21, rect.height()),
                    Qt::AlignRight | Qt::AlignVCenter, line.toString());
            }
            const int y = rect.center().y();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            if (row.data(BreakpointRole).toBool()) {
                painter.setBrush(row.data(MutedBreakpointRole).toBool() ? c.muted :
                    row.data(LogpointRole).toBool() ? QColor("#4398dc") : QColor("#e04b53"));
                if (row.data(LogpointRole).toBool())
                    painter.drawPolygon(QPolygon{QPoint(7, y - 6), QPoint(13, y), QPoint(7, y + 6), QPoint(1, y)});
                else
                    painter.drawEllipse(QPoint(7, y), 5, 5);
            }
            if (row.data(ExecutionRole).toBool()) {
                painter.setBrush(row.data(ExecutionBreakpointRole).toBool() ? QColor("#e04b53") : QColor("#ecad39"));
                painter.drawPolygon(QPolygon{QPoint(1, y - 5), QPoint(12, y), QPoint(1, y + 5)});
            }
        }
    }

    struct Destination {
        std::string id;
        Placement placement;
        QRect mark;
    };

    static bool libraryDrag(const QDropEvent& event)
    {
        return event.source() && event.source()->objectName() == QStringLiteral("blockLibrary") &&
            event.mimeData()->hasFormat(libraryMimeType);
    }

    Destination libraryDestination(QPoint point, QStringView token) const
    {
        auto target = destination(point);
        const auto index = indexAt(point);
        if (token == libraryToken(BlockKind::Global)) {
            const auto* block = findBlock(sheet_.document(), target.id);
            if (!block || !std::holds_alternative<Global>(block->content)) {
                target.id.clear();
                target.placement = Placement::After;
                const auto firstEvent = std::ranges::find_if_not(sheet_.document().blocks, [](const Block& row) {
                    return std::holds_alternative<Global>(row.content);
                });
                const auto row = static_cast<int>(firstEvent - sheet_.document().blocks.begin());
                const auto next = visualItemRect(topLevelItem(row));
                target.mark = QRect(1, next.isValid() ? next.top() : 1, viewport()->width() - 2, 1);
            }
            return target;
        }
        if (!index.isValid())
            return target;

        const auto rect = visualRect(index);
        if (token.startsWith(u"operator:"))
            return {index.data(Qt::UserRole).toString().toStdString(), Placement::Inside, rect.adjusted(3, 2, -3, -2)};
        if (point.y() <= rect.top() + 6 || point.y() >= rect.bottom() - 6 ||
            index.data(AddActionTargetRole).isValid())
            return target;
        const auto* block = findBlock(sheet_.document(), target.id);
        if (block && (isEvent(*block) || std::holds_alternative<Record>(block->content)))
            return {target.id, Placement::Inside, rect};

        return target;
    }

    Destination destination(QPoint point) const
    {
        const auto index = indexAt(point);
        const QRect line(1, point.y(), viewport()->width() - 2, 1);
        if (!index.isValid())
            return {{}, Placement::After, line};
        const auto add = index.data(AddActionTargetRole).toString();
        const auto rect = visualRect(index);
        if (!add.isEmpty())
            return {add.toStdString(), Placement::Inside, rect};
        const auto id = index.data(Qt::UserRole).toString().toStdString();
        const auto* block = findBlock(sheet_.document(), id);
        const bool nearTop = point.y() <= rect.top() + 6;
        const bool nearBottom = point.y() >= rect.bottom() - 6;
        if (block && isEvent(*block) && !nearTop && !nearBottom)
            return {id, Placement::Inside, rect};
        const bool before = point.y() < rect.center().y();
        return {id, before ? Placement::Before : Placement::After,
            QRect(rect.left(), before ? rect.top() : rect.bottom(), rect.width(), 1)};
    }

    const Theme& theme_;
    Sheet& sheet_;
    Gutter* gutter_;
    int lineCount_ = 0;
    QRect mark_;
};

void tag(QTreeWidgetItem& item, const std::string& id, int column = 0)
{
    item.setData(column, Qt::UserRole, display(id));
}

void markBehavior(QTreeWidgetItem& row, const Block& block)
{
    row.setData(0, DisabledRole, block.disabled);
    row.setData(0, AccentRole, display(block.accent));
    if (const auto badge = std::ranges::find(blockBadges, std::string_view(block.badge), &decltype(blockBadges)::value_type::first);
        badge != blockBadges.end())
        row.setData(0, GlyphRole, static_cast<int>(badge->second));
    QStringList details{row.toolTip(0).isEmpty() ? row.text(0) : row.toolTip(0)};
    if (block.disabled)
        details.append(QObject::tr("Disabled"));
    if (block.inverted)
        details.append(QObject::tr("Inverted condition"));
    if (!block.description.empty())
        details.append(display(block.description));
    if (!block.notes.empty())
        details.append(display(block.notes));
    row.setToolTip(0, details.join('\n'));
}

void showCondition(QTreeWidgetItem& row, const Block& condition)
{
    const auto& comparison = std::get<Compare>(condition.content);
    const auto code = QStringLiteral("%1 %2 %3").arg(display(comparison.left),
        display(comparisonName(comparison.operation)), display(comparison.right));
    tag(row, condition.id);
    row.setText(0, QObject::tr("Compare %1").arg(code));
    formatCell(row, 0, CellKind::Event, Icon::Compare, QObject::tr("Compare"));
    row.setData(0, OperandRole, display(comparison.left));
    row.setData(0, TrailingOperandsRole, QStringList{display(comparisonName(comparison.operation)) + ' ', display(comparison.right)});
    markBehavior(row, condition);
}

bool emptyString(const Global& variable)
{
    const auto value = display(variable.initializer).trimmed();
    return typeName(variable.type) == "string" && (value.isEmpty() || value == QStringLiteral("\"\""));
}

bool isGlobal(const Block& block)
{
    return std::holds_alternative<Global>(block.content);
}

QString parameterText(const Parameter& parameter)
{
    auto label = QStringLiteral("%1: %2").arg(display(parameter.name), display(typeName(parameter.type)));
    if (parameter.initializer)
        label += QStringLiteral(" = ") + display(*parameter.initializer);
    return label;
}

void showAction(QTreeWidgetItem& row, const Block& action, ArgumentHints hints, QStringList parameters)
{
    tag(row, action.id);
    QString label;
    QString code;
    Icon glyph = Icon::Number;
    const Global* initializer = nullptr;
    if (const auto* print = std::get_if<ConsolePrint>(&action.content)) {
        label = QObject::tr("Console.Print(");
        if (hints == ArgumentHints::All)
            label += QStringLiteral("value:");
        row.setData(0, OperandRole, display(print->argument));
        row.setData(0, TrailingOperandsRole, QStringList{QStringLiteral(")")});
        glyph = Icon::Print;
    } else if (const auto* assertion = std::get_if<Assertion>(&action.content)) {
        label = display(assertionName(assertion->kind)) + '(';
        row.setData(0, OperandRole, display(assertion->actual));
        QStringList trailing;
        if (assertion->kind == AssertionKind::Equal || assertion->kind == AssertionKind::Near)
            trailing << QStringLiteral(", ") << display(assertion->expected);
        if (assertion->kind == AssertionKind::Near)
            trailing << QStringLiteral(", ") << display(assertion->tolerance);
        trailing << QStringLiteral(")");
        row.setData(0, TrailingOperandsRole, trailing);
        glyph = Icon::Compare;
    } else if (const auto* assignment = std::get_if<SetGlobal>(&action.content)) {
        label = QObject::tr("Set");
        code = QObject::tr("%1 =").arg(display(assignment->name));
        row.setData(0, OperandRole, display(assignment->value));
    } else if (const auto* temporary = std::get_if<Local>(&action.content)) {
        label = (temporary->declaration.constant ? QObject::tr("Constant %1") : QObject::tr("Local %1"))
            .arg(display(typeName(temporary->declaration.type)));
        code = display(temporary->declaration.name);
        initializer = &temporary->declaration;
        glyph = Icon::Text;
    } else if (const auto* update = std::get_if<SetVariable>(&action.content)) {
        label = display(assignmentName(update->operation));
        label[0] = label[0].toUpper();
        code = display(update->target);
        if (update->operation != AssignmentOperation::Toggle && update->operation != AssignmentOperation::Reset)
            code += update->operation == AssignmentOperation::Set ? QStringLiteral(" =") : QObject::tr("  by");
        if (update->operation != AssignmentOperation::Toggle && update->operation != AssignmentOperation::Reset)
            row.setData(0, OperandRole, display(update->value));
    } else if (const auto* collection = std::get_if<CollectionUpdate>(&action.content)) {
        label = display(collectionOperationName(collection->operation));
        label[0] = label[0].toUpper();
        code = display(collection->collection);
        if (collection->operation == CollectionOperation::Set || collection->operation == CollectionOperation::Remove)
            code += QStringLiteral("[%1]").arg(display(collection->index));
        if (collectionUsesValue(collection->operation))
            code += collection->operation == CollectionOperation::Set ? QStringLiteral(" =") : QStringLiteral("  ←");
        if (collectionUsesValue(collection->operation))
            row.setData(0, OperandRole, display(collection->value));
        glyph = Icon::Panels;
    } else if (const auto* invoke = std::get_if<Invoke>(&action.content)) {
        label = QObject::tr("Call");
        if (parameters.isEmpty())
            if (const auto builtin = std::ranges::find(builtins, invoke->target, &Builtin::name); builtin != std::end(builtins))
                for (const auto& parameter : builtin->arguments())
                    parameters.push_back(QString::fromUtf8(parameter.name));
        code = display(invoke->target);
        QStringList parts;
        for (std::size_t i = 0; i < invoke->arguments.size(); ++i) {
            auto name = i < invoke->argumentNames.size() ? display(invoke->argumentNames[i]) : QString{};
            if (name.isEmpty() && (hints == ArgumentHints::All ||
                (hints == ArgumentHints::Multiple && invoke->arguments.size() > 1)))
                name = parameters.value(qsizetype(i));
            auto prefix = parts.isEmpty() ? QStringLiteral("(") : QStringLiteral(", ");
            if (!name.isEmpty())
                prefix += name + QStringLiteral(": ");
            parts.append({prefix, display(invoke->arguments[i])});
        }
        parts.push_back(parts.isEmpty() ? QStringLiteral("()") : QStringLiteral(")"));
        if (!invoke->destination.empty() || invoke->declareResult) {
            const auto destination = invoke->destination.empty() ? QObject::tr("<name>") : display(invoke->destination);
            row.setData(0, CallDestinationRole, invoke->declareResult ? QObject::tr("Local %1").arg(destination) : destination);
            row.setData(0, CallDeclaresResultRole, invoke->declareResult);
        }
        row.setData(0, TrailingOperandsRole, parts);
        glyph = callableIcon(invoke->target);
    } else if (const auto* event = std::get_if<EventAction>(&action.content)) {
        label = QCoreApplication::translate("FlowEvent", eventActionName(event->operation));
        glyph = Icon::Flag;
        row.setData(0, OperandRole, display(event->key));
        if (!event->argument.empty())
            row.setData(0, TrailingOperandsRole, QStringList{
                event->operation == EventOperation::Emit ? QObject::tr(" with ") : QObject::tr(" → "), display(event->argument)});
        else if (event->operation == EventOperation::Unsubscribe)
            row.setData(0, TrailingOperandsRole, QStringList{QObject::tr(" · all handlers")});
    } else if (const auto* unwrap = std::get_if<Unwrap>(&action.content)) {
        label = QObject::tr("Local");
        code = display(unwrap->name) + QStringLiteral(" =");
        row.setData(0, OperandRole, display(unwrap->value));
        row.setData(0, TrailingOperandsRole, QStringList{QObject::tr(" or return failure")});
        glyph = Icon::Text;
    } else if (const auto* result = std::get_if<Return>(&action.content)) {
        label = QObject::tr("Return");
        if (!result->value.empty())
            row.setData(0, OperandRole, display(result->value));
        glyph = Icon::Undo;
    } else if (std::holds_alternative<RunScenes>(action.content) || std::holds_alternative<GoToScene>(action.content)) {
        const auto* run = std::get_if<RunScenes>(&action.content);
        const auto* move = std::get_if<GoToScene>(&action.content);
        label = run ? QObject::tr("Run Scenes") : move->push ? QObject::tr("Push Scene") : QObject::tr("Go to Scene");
        code = display(run ? run->initial : move->target);
        glyph = run ? Icon::Run : move->push ? Icon::Add : Icon::Chevron;
        QStringList parts;
        for (const auto& argument : run ? run->arguments : move->arguments)
            parts.append({parts.isEmpty() ? QStringLiteral(" (") : QStringLiteral(", "),
                argument.empty() ? QObject::tr("default") : display(argument)});
        if (!parts.isEmpty())
            parts.push_back(QStringLiteral(")"));
        if (move && !move->destination.empty()) {
            const auto suffix = QStringLiteral(" → %1").arg(display(move->destination));
            if (parts.isEmpty())
                parts.push_back(suffix);
            else
                parts.back() += suffix;
        }
        if (!parts.isEmpty())
            row.setData(0, TrailingOperandsRole, parts);
    } else if (const auto* pop = std::get_if<PopScene>(&action.content)) {
        label = QObject::tr("Pop Scene");
        glyph = Icon::Undo;
        if (!pop->value.empty())
            row.setData(0, OperandRole, display(pop->value));
    } else if (const auto* timer = std::get_if<SceneTimer>(&action.content)) {
        label = timer->repeat ? QObject::tr("Repeat Scene Timer") : QObject::tr("Start Scene Timer");
        glyph = Icon::Build;
        code = QObject::tr("%1 for").arg(display(timer->name));
        row.setData(0, OperandRole, display(timer->seconds));
        row.setData(0, TrailingOperandsRole, QStringList{QObject::tr(" seconds")});
    } else if (const auto* timer = std::get_if<CancelSceneTimer>(&action.content)) {
        label = QObject::tr("Cancel Scene Timer");
        glyph = Icon::Stop;
        code = display(timer->name);
    } else if (std::holds_alternative<StopScenes>(action.content)) {
        label = QObject::tr("Stop Scenes");
        glyph = Icon::Stop;
    } else {
        const bool exit = std::get<LoopControl>(action.content) == LoopControl::Break;
        label = exit ? QObject::tr("Break") : QObject::tr("Continue");
        glyph = exit ? Icon::Stop : Icon::Redo;
    }
    row.setText(0, code.isEmpty() ? label : label + " " + code);
    if (row.data(0, OperandRole).isValid())
        row.setText(0, row.text(0) + ' ' + row.data(0, OperandRole).toString());
    const auto trailing = row.data(0, TrailingOperandsRole).toStringList();
    if (!trailing.isEmpty())
        row.setText(0, row.text(0) + trailing.join(QString{}));
    if (row.data(0, CallDestinationRole).isValid())
        row.setText(0, row.data(0, CallDestinationRole).toString() + QStringLiteral(" = ") + row.text(0));
    formatCell(row, 0, CellKind::Action, glyph, label, code);
    if (row.data(0, OperandRole).isValid())
        row.setToolTip(0, row.text(0) + '\n' + QObject::tr("Double-click to edit the value inline."));
    else if (std::holds_alternative<RunScenes>(action.content) || std::holds_alternative<GoToScene>(action.content))
        row.setToolTip(0, row.text(0) + '\n' + QObject::tr("Double-click to open the target scene."));
    if (initializer) {
        const bool empty = emptyString(*initializer);
        row.setText(0, row.text(0) + (empty ? QObject::tr(" <empty>") :
            QStringLiteral(" = %1").arg(display(initializer->initializer))));
        row.setData(0, InitializerRole, display(initializer->initializer));
        row.setData(0, EmptyInitializerRole, empty);
        row.setToolTip(0, row.text(0));
    }
    markBehavior(row, action);
}

} // namespace

class SheetEdit final : public QUndoCommand {
public:
    SheetEdit(Sheet& sheet, Document after, std::vector<std::string> selection, const QString& label)
        : QUndoCommand(label), sheet_(sheet), before_(sheet.document_), after_(std::move(after)),
          selectedBefore_(sheet.selectedIds()), selectedAfter_(std::move(selection))
    {
    }

    void undo() override { apply(before_, selectedBefore_); }
    void redo() override { apply(after_, selectedAfter_); }

private:
    void apply(const Document& document, const std::vector<std::string>& selection)
    {
        sheet_.document_ = document;
        sheet_.refresh(selection.empty() ? std::string_view{} : selection.back());
        sheet_.restoreSelection(selection);
        emit sheet_.blockSelected();
        emit sheet_.documentChanged();
    }

    Sheet& sheet_;
    Document before_;
    Document after_;
    std::vector<std::string> selectedBefore_;
    std::vector<std::string> selectedAfter_;
};

Sheet::Sheet(QString path, Document document, Theme theme, QWidget* parent)
    : QWidget(parent), path_(std::move(path)), diskRevision_(fileRevision(path_)), document_(std::move(document)), theme_(theme),
      tree_(new SheetTree(theme_, *this))
{
    auto* layout = new QHBoxLayout(this);
    setObjectName("sheetPage");
    layout->setContentsMargins(17, 8, 20, 8);
    layout->setSpacing(0);
    layout->addWidget(static_cast<SheetTree*>(tree_)->gutterWidget());
    layout->addWidget(tree_, 1);
    tree_->setObjectName("eventSheet");
    tree_->setHeaderLabel(tr("Event sheet"));
    tree_->header()->setSectionResizeMode(QHeaderView::Interactive);
    tree_->setHeaderHidden(true);
    tree_->header()->setStretchLastSection(true);
    tree_->setItemDelegate(new SheetDelegate(*tree_, theme_, editorPreferences_, argumentHints_, expressionHints_));
    tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tree_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree_->setSelectionBehavior(QAbstractItemView::SelectItems);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setIndentation(eventIndent);
    auto sheetFont = tree_->font();
    sheetFont.setPixelSize(editorPreferences_.textSize);
    tree_->setFont(sheetFont);
    connect(tree_->selectionModel(), &QItemSelectionModel::currentChanged, this, &Sheet::blockSelected);
    tree_->setDragEnabled(true);
    tree_->setAcceptDrops(true);
    tree_->viewport()->setAcceptDrops(true);
    tree_->setDefaultDropAction(Qt::MoveAction);
    tree_->setDragDropMode(QAbstractItemView::DragDrop);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tree_, &QWidget::customContextMenuRequested, this, &Sheet::showContextMenu);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int column) {
        const auto id = item->data(column, Qt::UserRole).toString().toStdString();
        if (const auto* block = findBlock(document_, id)) {
            if (const auto* run = std::get_if<RunScenes>(&block->content)) {
                emit openSceneRequested(display(run->initial));
                return;
            }
            if (const auto* go = std::get_if<GoToScene>(&block->content)) {
                emit openSceneRequested(display(go->target));
                return;
            }
        }
        if (editingLocked_)
            return;
        if (id.empty()) {
            if (item->data(column, SceneParameterRole).isValid()) {
                tree_->setCurrentItem(item, column);
                emit sceneParametersRequested();
                return;
            }
            const auto owner = item->data(column, TypeMemberOwnerRole).toString();
            if (!owner.isEmpty()) {
                selectBlock(owner.toStdString());
                emit editRequested();
            }
            return;
        }
        if (!item->data(column, OperandRole).isValid()) {
            selectBlock(id);
            emit editRequested();
            return;
        }
        const auto row = tree_->visualItemRect(item);
        const auto anchor = tree_->viewport()->mapToGlobal(QPoint(tree_->columnViewportPosition(column), row.bottom()));
        editInlineExpression(this, anchor, theme_, item->data(column, OperandRole).toString(), inlineChoices_, inlineCalls_,
            [this, id](const QString& expression) {
                if (selectedId() != id)
                    return;
                auto content = selectedBlock()->content;
                if (auto* operand = expressionOperand(content)) {
                    *operand = expression.toStdString();
                    editBlock(std::move(content));
                }
            }, editorPreferences_);
    });
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int column) {
        const auto event = item->data(column, AddActionTargetRole).toString();
        if (event.isEmpty() || editingLocked_)
            return;
        const auto position = tree_->visualItemRect(item).bottomLeft()
            + QPoint(tree_->columnViewportPosition(column), 0);
        selectBlock(event.toStdString());
        QMenu menu(this);
        if (const auto* container = selectedBlock(); container && std::holds_alternative<Match>(container->content)) {
            insertLibrary(libraryToken(BlockKind::Case));
            return;
        }
        addActionMenu(menu);
        menu.exec(tree_->viewport()->mapToGlobal(position));
    });
    std::stable_partition(document_.blocks.begin(), document_.blocks.end(), isGlobal);
    refresh({});
}

std::string Sheet::selectedId() const
{
    const auto* item = tree_->currentItem();
    return item ? item->data(tree_->currentColumn(), Qt::UserRole).toString().toStdString() : std::string{};
}

std::vector<std::string> Sheet::selectedIds() const
{
    std::vector<std::string> ids;
    for (const auto& index : tree_->selectionModel()->selectedIndexes()) {
        auto id = index.data(Qt::UserRole).toString().toStdString();
        if (!id.empty())
            ids.push_back(std::move(id));
    }
    const auto active = selectedId();
    if (const auto found = std::ranges::find(ids, active); found != ids.end())
        std::rotate(found, found + 1, ids.end());
    return ids;
}

void Sheet::restoreSelection(const std::vector<std::string>& ids)
{
    const QSignalBlocker selectionSignals(tree_->selectionModel());
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        for (int column = 0; column < tree_->columnCount(); ++column) {
            const auto id = (*it)->data(column, Qt::UserRole).toString().toStdString();
            if (std::ranges::find(ids, id) != ids.end()) {
                for (auto* parent = (*it)->parent(); parent; parent = parent->parent())
                    parent->setExpanded(true);
                tree_->selectionModel()->select(tree_->indexFromItem(*it, column), QItemSelectionModel::Select);
            }
        }
    }
}

const Block* Sheet::selectedBlock() const
{
    return findBlock(document_, selectedId());
}

const Parameter* Sheet::selectedSceneParameter(std::string* owner) const
{
    const auto* item = tree_->currentItem();
    if (!item)
        return nullptr;
    const auto parameter = item->data(0, SceneParameterRole);
    if (!parameter.isValid())
        return nullptr;
    const auto id = item->data(0, TypeMemberOwnerRole).toString().toStdString();
    const auto* block = findBlock(document_, id);
    const auto* scene = block ? std::get_if<Scene>(&block->content) : nullptr;
    const auto index = parameter.toUInt();
    if (!scene || index >= scene->parameters.size())
        return nullptr;
    if (owner)
        *owner = id;
    return &scene->parameters[index];
}

const Block* Sheet::selectedContainer() const
{
    return selectedEvent(document_.blocks, selectedId());
}

bool Sheet::dropBlock(std::string_view source, std::string_view target, Placement placement)
{
    if (editingLocked_)
        return false;
    auto moved = flow::moveBlock(document_, source, target, placement);
    if (!moved) {
        emit message(display(moved.error()));
        return false;
    }
    if (*moved == document_)
        return false;
    change(std::move(*moved), std::string(source), tr("Move block"));
    return true;
}

bool Sheet::dropLibrary(QStringView token, std::string_view target, Placement placement, bool preview)
{
    if (token.startsWith(u"operator:") && !editingLocked_) {
        const auto* block = findBlock(document_, target);
        const auto* value = block ? expressionOperand(block->content) : nullptr;
        if (!value)
            return false;
        const auto seed = expressionWithOperator(token.sliced(9), display(*value));
        if (seed.isEmpty())
            return false;
        if (!preview) {
            const auto id = std::string(target);
            selectBlock(id);
            const auto anchor = tree_->viewport()->mapToGlobal(tree_->visualItemRect(tree_->currentItem()).bottomLeft());
            editInlineExpression(this, anchor, theme_, seed, inlineChoices_, inlineCalls_, [this, id](const QString& expression) {
                auto after = document_;
                if (auto* selected = findBlock(after, id))
                    if (auto* operand = expressionOperand(selected->content)) {
                        *operand = expression.toStdString();
                        change(std::move(after), id, tr("Insert expression operator"));
                    }
            }, editorPreferences_);
        }
        return true;
    }
    if (!libraryFactory_ || editingLocked_)
        return false;
    auto entry = libraryFactory_(token, target, false);
    if (!entry)
        return false;
    if (placement == Placement::Inside && std::holds_alternative<Routine>(entry->content)) {
        const auto* destination = findBlock(document_, target);
        if (destination && std::holds_alternative<Record>(destination->content))
            placement = Placement::After;
    }
    const auto id = storage::newId();
    auto checked = flow::insertBlock(document_, newLibraryBlock(id, std::move(entry->content)),
        entry->condition, target, placement);
    if (!checked || preview)
        return checked.has_value();

    entry = libraryFactory_(token, target, true);
    if (!entry)
        return false;
    auto inserted = flow::insertBlock(document_, newLibraryBlock(id, std::move(entry->content)),
        entry->condition, target, placement);
    if (!inserted) {
        emit message(display(inserted.error()));
        return false;
    }
    change(std::move(*inserted), id, tr("Insert block"));
    emit libraryInserted(token.toString());
    return true;
}

void Sheet::insertLibrary(QStringView token)
{
    if (!libraryFactory_ || editingLocked_)
        return;
    const auto previous = selectedId();
    if (token.startsWith(u"operator:")) {
        if (!dropLibrary(token, previous, Placement::Inside, false))
            emit message(tr("Select a block that has an expression, or drop the operator onto its row."));
        return;
    }
    auto entry = libraryFactory_(token, previous, true);
    if (!entry)
        return;
    if (entry->condition)
        addCondition();
    else
        addBlock(std::move(entry->content));
    if (selectedId() != previous)
        emit libraryInserted(token.toString());
}

void Sheet::selectBlock(std::string_view id)
{
    if (id.empty()) {
        tree_->clearSelection();
        tree_->setCurrentItem(nullptr);
        return;
    }

    const auto target = display(id);
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        for (int column = 0; column < tree_->columnCount(); ++column) {
            if ((*it)->data(column, Qt::UserRole).toString() == target) {
                for (auto* parent = (*it)->parent(); parent; parent = parent->parent())
                    parent->setExpanded(true);
                tree_->setCurrentItem(*it, column);
                tree_->scrollToItem(*it);
                return;
            }
        }
    }
}

void Sheet::refresh(std::string_view selection)
{
    const QSignalBlocker treeSignals(tree_);
    const QSignalBlocker selectionSignals(tree_->selectionModel());
    const int scroll = tree_->verticalScrollBar()->value();
    QSet<QString> collapsed;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        if ((*it)->childCount() && !(*it)->isExpanded())
            collapsed.insert((*it)->data(0, Qt::UserRole).toString());
    }
    tree_->clear();
    int eventNumber = 0;
    const auto showEvent = [&](const auto& self, QTreeWidgetItem& row, const Block& block) -> void {
        tag(row, block.id);
        row.setData(0, EventNumberRole, ++eventNumber);
        const auto* routine = std::get_if<Routine>(&block.content);
        if (std::holds_alternative<Compare>(block.content)) {
            showCondition(row, block);
        } else if (const auto* match = std::get_if<Match>(&block.content)) {
            row.setText(0, tr("Match %1").arg(display(match->subject)));
            formatCell(row, 0, CellKind::Event, Icon::Compare, tr("Match"));
            row.setData(0, OperandRole, display(match->subject));
        } else if (const auto* arm = std::get_if<MatchArm>(&block.content)) {
            const auto caption = arm->pattern == "_" ? tr("Otherwise") : tr("Case %1").arg(display(arm->pattern));
            const auto binding = arm->binding.empty() ? QString{} : QStringLiteral("(%1)").arg(display(arm->binding));
            row.setText(0, binding.isEmpty() ? caption : caption + ' ' + binding);
            formatCell(row, 0, CellKind::Event, Icon::Compare, caption, binding);
        } else if (const auto* condition = std::get_if<If>(&block.content)) {
            row.setText(0, tr("If %1").arg(display(condition->test)));
            formatCell(row, 0, CellKind::Event, Icon::Compare, tr("If"));
            row.setData(0, OperandRole, display(condition->test));
        } else if (const auto* alternative = std::get_if<ElseIf>(&block.content)) {
            row.setText(0, tr("Else If %1").arg(display(alternative->test)));
            formatCell(row, 0, CellKind::Event, Icon::Compare, tr("Else If"));
            row.setData(0, OperandRole, display(alternative->test));
        } else if (std::holds_alternative<Else>(block.content)) {
            row.setText(0, tr("Else"));
            formatCell(row, 0, CellKind::Event, Icon::Compare, row.text(0));
        } else if (const auto* loop = std::get_if<Repeat>(&block.content)) {
            row.setText(0, tr("Repeat %1").arg(display(loop->count)));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("Repeat"));
            row.setData(0, OperandRole, display(loop->count));
        } else if (const auto* loop = std::get_if<ForRange>(&block.content)) {
            const auto code = tr("%1 from %2 through %3  ·  step %4").arg(
                display(loop->index), display(loop->start), display(loop->end), display(loop->step));
            row.setText(0, tr("For %1").arg(code));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("For"), tr("%1 from").arg(display(loop->index)));
            row.setData(0, OperandRole, display(loop->start));
            row.setData(0, TrailingOperandsRole, QStringList{tr("through "), display(loop->end), tr("step "), display(loop->step)});
        } else if (const auto* loop = std::get_if<While>(&block.content)) {
            row.setText(0, tr("While %1").arg(display(loop->test)));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("While"));
            row.setData(0, OperandRole, display(loop->test));
        } else if (const auto* each = std::get_if<ForEach>(&block.content)) {
            const auto binding = each->index.empty() ? display(each->item) :
                QStringLiteral("%1, %2").arg(display(each->item), display(each->index));
            const auto code = tr("%1 in %2").arg(binding, display(each->collection));
            row.setText(0, tr("For Each %1").arg(code));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("For Each"), tr("%1 in").arg(binding));
            row.setData(0, OperandRole, display(each->collection));
        } else if (const auto* scene = std::get_if<Scene>(&block.content)) {
            row.setText(0, document_.kind == SheetKind::Scene ? display(scene->name) : tr("Scene %1").arg(display(scene->name)));
            formatCell(row, 0, CellKind::Event, Icon::Panels, row.text(0),
                scene->result == DeclaredType{Type::Void} ? QString{} : QStringLiteral("→ %1").arg(display(typeName(scene->result))));
        } else if (const auto* phase = std::get_if<ScenePhase>(&block.content)) {
            const auto glyph = *phase == ScenePhase::Enter ? Icon::Flag : *phase == ScenePhase::Update ? Icon::Redo :
                *phase == ScenePhase::Draw ? Icon::Inspect : *phase == ScenePhase::Suspend ? Icon::Pause :
                *phase == ScenePhase::Resume ? Icon::Run : Icon::Undo;
            row.setText(0, tr(scenePhaseName(*phase)));
            formatCell(row, 0, CellKind::Event, glyph, row.text(0));
        } else if (std::holds_alternative<Defer>(block.content)) {
            row.setText(0, tr("Defer"));
            formatCell(row, 0, CellKind::Event, Icon::Undo, row.text(0));
        } else if (const auto* group = std::get_if<Group>(&block.content)) {
            row.setText(0, display(group->name));
            formatCell(row, 0, CellKind::Event, Icon::Folder, row.text(0));
        } else if (const auto* test = std::get_if<TestCase>(&block.content)) {
            row.setText(0, tr("Test %1").arg(display(test->name)));
            formatCell(row, 0, CellKind::Event, Icon::Flag, tr("Test"), display(test->name));
        } else if (routine) {
            const auto title = !routine->nativeSymbol.empty() ? tr("Native Function %1").arg(display(routine->name))
                : routine->owner.empty() ? tr("Function %1").arg(display(routine->name))
                : (routine->role == Routine::Role::Constructor ? tr("Constructor %1.%2") :
                   routine->role == Routine::Role::Property ? tr("Property %1.%2") : tr("Method %1.%2"))
                    .arg(display(routine->owner), display(routine->name));
            const auto genericTitle = title + typeParameterSuffix(routine->typeParameters);
            row.setText(0, genericTitle);
            formatCell(row, 0, CellKind::Event, Icon::Function, genericTitle,
                QStringLiteral("→ %1").arg(display(typeName(routine->result))));
        } else {
            row.setText(0, tr("On Application Start"));
            formatCell(row, 0, CellKind::Event, Icon::Flag, row.text(0));
        }
        if (!std::holds_alternative<Compare>(block.content))
            markBehavior(row, block);
        const auto* scene = std::get_if<Scene>(&block.content);
        if (routine || scene) {
            const auto& parameters = routine ? routine->parameters : scene->parameters;
            for (unsigned index = 0; index < parameters.size(); ++index) {
                auto* child = new QTreeWidgetItem(&row);
                child->setText(0, parameterText(parameters[index]));
                if (scene) {
                    child->setData(0, TypeMemberOwnerRole, display(block.id));
                    child->setData(0, SceneParameterRole, index);
                    child->setToolTip(0, tr("Scene entry parameter. Double-click to edit entry parameters."));
                }
                formatCell(*child, 0, CellKind::Declaration, Icon::Text, {}, child->text(0));
                child->setFlags(child->flags() & ~Qt::ItemIsDragEnabled);
            }
        }
        if (routine && !routine->nativeSymbol.empty()) {
            row.setToolTip(0, tr("C symbol %1").arg(display(routine->nativeSymbol)));
            row.setExpanded(!collapsed.contains(display(block.id)));
            return;
        }
        for (const auto& condition : block.conditions) {
            auto* child = new QTreeWidgetItem(&row);
            showCondition(*child, condition);
            child->setData(0, EventNumberRole, ++eventNumber);
        }
        for (const auto& statement : block.children) {
            auto* child = new QTreeWidgetItem(&row);
            if (isAction(statement)) {
                showAction(*child, statement, argumentHints_, callParameters_.value(display(statement.id)));
                child->setData(0, EventNumberRole, ++eventNumber);
            } else if (const auto* comment = std::get_if<Comment>(&statement.content)) {
                tag(*child, statement.id);
                child->setText(0, display(comment->text));
                formatCell(*child, 0, CellKind::Comment, Icon::Comment, child->text(0));
                markBehavior(*child, statement);
            } else {
                self(self, *child, statement);
            }
        }
        if (std::holds_alternative<Scene>(block.content)) {
            row.setExpanded(!collapsed.contains(display(block.id)));
            return;
        }
        auto* link = new QTreeWidgetItem(&row);
        link->setText(0, std::holds_alternative<Match>(block.content) ? tr("+ Add case") : tr("+ Add action"));
        link->setData(0, KindRole, static_cast<int>(CellKind::AddAction));
        link->setData(0, LabelRole, link->text(0));
        link->setData(0, AddActionTargetRole, display(block.id));
        link->setFlags(link->flags() & ~Qt::ItemIsDragEnabled);
        row.setExpanded(!collapsed.contains(display(block.id)));
    };
    const auto showTypeMember = [](QTreeWidgetItem& owner, const std::string& id, const QString& name,
                                   const QString& type = {}) {
        auto* row = new QTreeWidgetItem(&owner);
        row->setText(0, type.isEmpty() ? name : QStringLiteral("%1: %2").arg(name, type));
        row->setData(0, TypeMemberOwnerRole, display(id));
        row->setData(0, TypeMemberNameRole, name);
        row->setFlags(row->flags() & ~Qt::ItemIsDragEnabled);
        formatCell(*row, 0, CellKind::Declaration, type.isEmpty() ? Icon::Number : Icon::Text, name, type);
    };
    const auto localOwner = [this](const Block& block) -> const Record* {
        const auto* method = std::get_if<Routine>(&block.content);
        if (document_.kind == SheetKind::Flow || !method || method->owner.empty())
            return nullptr;
        for (const auto& candidate : document_.blocks)
            if (const auto* definition = std::get_if<Record>(&candidate.content); definition && definition->name == method->owner)
                return definition;
        return nullptr;
    };
    for (const auto& block : document_.blocks) {
        if (localOwner(block))
            continue;
        auto* row = new QTreeWidgetItem(tree_);
        tag(*row, block.id);
        if (const auto* comment = std::get_if<Comment>(&block.content)) {
            row->setText(0, display(comment->text));
            row->setFirstColumnSpanned(true);
            row->setBackground(0, colors(theme_).comment);
            formatCell(*row, 0, CellKind::Comment, Icon::Comment, row->text(0));
        } else if (const auto* global = std::get_if<Global>(&block.content)) {
            const auto prefix = global->constant ? tr("Global constant %1") : tr("Global %1");
            row->setText(0, (prefix + "   %2").arg(display(typeName(global->type)), display(global->name)));
            const bool empty = emptyString(*global);
            const auto initializer = empty ? tr("<empty>") : display(global->initializer);
            formatCell(*row, 0, CellKind::Declaration, Icon::Globe, prefix.arg(display(typeName(global->type))),
                       display(global->name));
            row->setFirstColumnSpanned(true);
            row->setData(0, InitializerRole, display(global->initializer));
            row->setData(0, EmptyInitializerRole, empty);
            row->setText(0, row->text(0) + (empty ? QStringLiteral(" ") : QStringLiteral(" = ")) + initializer);
            row->setToolTip(0, row->text(0));
        } else if (const auto* record = std::get_if<Record>(&block.content)) {
            const auto name = display(record->name) + typeParameterSuffix(record->typeParameters);
            const auto label = (record->byValue ? tr("Value Struct %1") : tr("Struct %1")).arg(name);
            row->setText(0, label);
            formatCell(*row, 0, CellKind::Declaration, Icon::Panels, label);
            row->setFirstColumnSpanned(true);
            for (const auto& contract : record->interfaces)
                showTypeMember(*row, block.id, tr("Implements %1").arg(display(contract)));
            for (const auto& field : record->fields) {
                auto value = display(typeName(field.type));
                if (field.initializer)
                    value += QStringLiteral(" = ") + display(*field.initializer);
                showTypeMember(*row, block.id, display(field.name), value);
            }
            for (const auto& method : document_.blocks)
                if (localOwner(method) == record)
                    showEvent(showEvent, *new QTreeWidgetItem(row), method);
            row->setExpanded(!collapsed.contains(display(block.id)));
        } else if (const auto* contract = std::get_if<Interface>(&block.content)) {
            const auto label = tr("Interface %1").arg(display(contract->name));
            row->setText(0, label);
            row->setFirstColumnSpanned(true);
            formatCell(*row, 0, CellKind::Declaration, Icon::Panels, label);
            for (const auto& member : contract->members) {
                QStringList parameters;
                for (const auto& parameter : member.parameters)
                    parameters.push_back(parameterText(parameter));
                const auto declaration = member.property ? display(member.name) :
                    QStringLiteral("%1(%2)").arg(display(member.name), parameters.join(", "));
                showTypeMember(*row, block.id, declaration, display(typeName(member.result)));
            }
            row->setExpanded(!collapsed.contains(display(block.id)));
        } else if (const auto* enumeration = std::get_if<Enum>(&block.content)) {
            const auto label = tr("Enum %1").arg(display(enumeration->name));
            row->setText(0, label);
            row->setFirstColumnSpanned(true);
            formatCell(*row, 0, CellKind::Declaration, Icon::Panels, label);
            for (std::size_t i = 0; i < enumeration->members.size(); ++i) {
                const auto value = enumeration->values.empty() ? std::nullopt : enumeration->values[i];
                auto member = display(enumeration->members[i]);
                if (value)
                    member += QStringLiteral(" = %1").arg(*value);
                showTypeMember(*row, block.id, member);
            }
            row->setExpanded(!collapsed.contains(display(block.id)));
        } else {
            showEvent(showEvent, *row, block);
            continue;
        }
        markBehavior(*row, block);
    }
    static_cast<SheetTree*>(tree_)->setGutterLineCount(eventNumber);
    updateDebugMarkers();
    selectBlock(selection);
    if (selection.empty())
        tree_->verticalScrollBar()->setValue(scroll);
}

bool Sheet::canBreakAt(std::string_view id) const
{
    const auto* block = findBlock(document_, id);
    return block && (isEvent(*block) || isAction(*block) || isGlobal(*block));
}

void Sheet::toggleBreakpoint(const QString& block)
{
    if (!canBreakAt(block.toStdString()))
        return;
    const bool enabled = !breakpoints_.remove(block);
    if (enabled)
        breakpoints_.insert(block);
    updateDebugMarkers();
    emit breakpointChanged(block, enabled);
}

void Sheet::setBreakpoints(QSet<QString> blocks, QSet<QString> disabled, QSet<QString> logpoints)
{
    breakpoints_ = std::move(blocks);
    mutedBreakpoints_ = std::move(disabled);
    logpoints_ = std::move(logpoints);
    updateDebugMarkers();
}

void Sheet::setExecutionBlock(QString block, bool breakpoint)
{
    if (executionBlock_ == block && executionBreakpoint_ == breakpoint)
        return;
    executionBlock_ = std::move(block);
    executionBreakpoint_ = breakpoint;
    updateDebugMarkers();
}

void Sheet::setEditingLocked(bool locked)
{
    editingLocked_ = locked;
    tree_->setDragEnabled(!locked);
    tree_->setAcceptDrops(!locked);
    tree_->viewport()->setAcceptDrops(!locked);
}

void Sheet::setLiveDiagnostic(const QString& block, const QString& message, const QVariant& expression)
{
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto* row = *it;
        const auto old = row->data(0, DiagnosticRole);
        if (old.isValid()) {
            auto tip = row->toolTip(0);
            const auto suffix = '\n' + old.toString();
            if (tip.endsWith(suffix))
                tip.chop(suffix.size());
            row->setToolTip(0, tip);
            row->setData(0, DiagnosticRole, {});
            row->setData(0, DiagnosticExpressionRole, {});
        }
        if (!block.isEmpty() && row->data(0, Qt::UserRole).toString() == block) {
            row->setData(0, DiagnosticRole, message);
            row->setData(0, DiagnosticExpressionRole, expression);
            row->setToolTip(0, row->toolTip(0) + '\n' + message);
        }
    }
}

void Sheet::updateDebugMarkers()
{
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        const auto id = (*it)->data(0, Qt::UserRole).toString();
        (*it)->setData(0, BreakpointRole, breakpoints_.contains(id));
        (*it)->setData(0, MutedBreakpointRole, mutedBreakpoints_.contains(id));
        (*it)->setData(0, LogpointRole, logpoints_.contains(id));
        const bool active = !id.isEmpty() && id == executionBlock_;
        (*it)->setData(0, ExecutionRole, active);
        (*it)->setData(0, ExecutionBreakpointRole, active && executionBreakpoint_);
    }
    tree_->viewport()->update();
    static_cast<SheetTree*>(tree_)->updateGutter();
}

void Sheet::setInlineChoices(QStringList choices, std::vector<CallChoices> callChoices)
{
    inlineChoices_ = std::move(choices);
    inlineCalls_ = std::move(callChoices);
}

void Sheet::setCallSignatures(std::span<const ResolvedCall> calls,
    std::shared_ptr<const ExpressionArgumentHints> expressionHints)
{
    QHash<QString, QStringList> parameters;
    for (const auto& call : calls) {
        if (call.location.documentId != document_.id)
            continue;
        QStringList names;
        for (const auto& parameter : call.parameters)
            names.push_back(display(parameter.name));
        parameters.insert(display(call.location.blockId), std::move(names));
    }
    const bool expressionLabelsChanged = !expressionHints_ || *expressionHints_ != *expressionHints;
    expressionHints_ = std::move(expressionHints);
    if (callParameters_ != parameters) {
        callParameters_ = std::move(parameters);
        refreshCallLabels();
    } else if (expressionLabelsChanged) {
        tree_->doItemsLayout();
        tree_->viewport()->update();
    }
}

void Sheet::setArgumentHints(ArgumentHints hints)
{
    if (argumentHints_ == hints)
        return;
    argumentHints_ = hints;
    refreshCallLabels();
}

void Sheet::refreshCallLabels()
{
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto& row = **it;
        const auto id = row.data(0, Qt::UserRole).toString();
        if (const auto* action = findBlock(document_, id.toStdString()); action &&
            (std::holds_alternative<Invoke>(action->content) || std::holds_alternative<ConsolePrint>(action->content)))
            showAction(row, *action, argumentHints_, callParameters_.value(id));
    }
    tree_->doItemsLayout();
    tree_->viewport()->update();
}

void Sheet::setEditorPreferences(EditorPreferences preferences)
{
    if (editorPreferences_ == preferences)
        return;
    if (editorPreferences_.textSize != preferences.textSize) {
        auto font = tree_->font();
        font.setPixelSize(preferences.textSize);
        tree_->setFont(font);
    }
    editorPreferences_ = preferences;
    tree_->doItemsLayout();
    tree_->viewport()->update();
    static_cast<SheetTree*>(tree_)->updateGutter();
}

void Sheet::setTheme(Theme theme)
{
    const auto scroll = tree_->verticalScrollBar()->value();
    theme_ = theme;
    refresh(selectedId());
    tree_->verticalScrollBar()->setValue(scroll);
}

void Sheet::change(Document after, std::string selection, const QString& description)
{
    std::vector<std::string> ids;
    if (!selection.empty())
        ids.push_back(std::move(selection));
    change(std::move(after), std::move(ids), description);
}

void Sheet::applyExtraction(Document document, std::string selection)
{
    change(std::move(document), std::move(selection), tr("Extract Function"));
}

void Sheet::change(Document after, std::vector<std::string> selection, const QString& description)
{
    if (after == document_)
        return;
    if (editingLocked_) {
        emit message(tr("Stop debugging to edit the sheet."));
        return;
    }
    if (after.kind == SheetKind::Flow && std::ranges::any_of(after.blocks, [&](const Block& block) {
            return std::holds_alternative<Scene>(block.content) && !findBlock(document_, block.id);
        })) {
        emit message(tr("Choose Project → Add Scene."));
        return;
    }
    if (const auto result = validate(after); !result) {
        emit message(display(result.error()));
        return;
    }
    history_.push(new SheetEdit(*this, std::move(after), std::move(selection), description));
}

QAction* Sheet::addLibraryAction(QMenu& menu, const QIcon& glyph, const QString& title, const QString& token)
{
    auto* action = menu.addAction(glyph, title, this, [this, token] { insertLibrary(token); });
    action->setData(token);
    return action;
}

void Sheet::addActionMenu(QMenu& menu)
{
    const auto scope = symbolsAt(std::span(&document_, 1), document_.id, selectedId());
    const auto available = [&](BlockKind kind) {
        if (isTestingBlock(kind))
            return document_.kind == SheetKind::Tests && kind != BlockKind::Test;
        if (kind == BlockKind::Break || kind == BlockKind::Continue)
            return scope.inLoop;
        if (kind == BlockKind::RunScenes)
            return scope.inApplication;
        if (kind == BlockKind::GoToScene || kind == BlockKind::StopScenes ||
            kind == BlockKind::PushScene || kind == BlockKind::PopScene)
            return scope.scenePhase == ScenePhase::Enter || scope.scenePhase == ScenePhase::Update;
        if (kind == BlockKind::StartSceneTimer || kind == BlockKind::CancelSceneTimer)
            return scope.scenePhase.has_value();
        return (kind != BlockKind::Return && kind != BlockKind::Unwrap) || scope.inRoutine;
    };
    const auto addBlockEntry = [&](QMenu& group, const LibraryBlock& entry) {
        const auto title = tr(entry.title);
        if (libraryFactory_)
            addLibraryAction(group, icon(entry.glyph), title, libraryToken(entry.kind));
        else
            group.addAction(icon(entry.glyph), title, this, [this, kind = entry.kind] {
                if (auto content = makeBlock(kind))
                    addBlock(std::move(*content));
            });
    };
    auto* standard = menu.addMenu(icon(Icon::File), tr("Standard Library"));
    auto* more = new QMenu(tr("More Blocks"), &menu);
    QHash<QString, QMenu*> standardSections;
    QHash<QString, QMenu*> blockSections;
    if (document_.kind == SheetKind::Tests) {
        auto* assertions = menu.addMenu(icon(Icon::Compare), tr("Assertions"));
        for (const auto& entry : libraryBlocks())
            if (isTestingBlock(entry.kind) && entry.action)
                addBlockEntry(*assertions, entry);
    }
    const BlockKind common[]{BlockKind::If, BlockKind::Match, BlockKind::Local, BlockKind::Set,
        BlockKind::Repeat, BlockKind::While, BlockKind::ForEach, BlockKind::Return, BlockKind::Continue, BlockKind::Break,
        BlockKind::RunScenes, BlockKind::GoToScene, BlockKind::StopScenes};
    const auto blocks = libraryBlocks();
    for (const auto& entry : libraryBlocks()) {
        const bool frequentlyNeeded = std::ranges::find(common, entry.kind) != std::end(common);
        const bool nestable = entry.kind == BlockKind::For || entry.kind == BlockKind::SubEvent ||
            entry.kind == BlockKind::HasValue || entry.kind == BlockKind::IsOk || entry.kind == BlockKind::Defer;
        if (isTestingBlock(entry.kind) || (!entry.action && !frequentlyNeeded && !nestable) || !available(entry.kind))
            continue;
        const auto category = tr(entry.category);
        auto*& group = (entry.standard ? standardSections : blockSections)[category];
        if (!group)
            group = (entry.standard ? standard : more)->addMenu(category);
        addBlockEntry(*group, entry);
    }
    emit populateCallActions(menu, *standard, *more);
    menu.addSeparator();
    for (const auto kind : common) {
        const auto entry = std::ranges::find(blocks, kind, &LibraryBlock::kind);
        if (available(kind) && entry != blocks.end())
            addBlockEntry(menu, *entry);
    }
    menu.addMenu(more);

    const QSettings settings;
    if (!settings.value("blockMenu/personalized", true).toBool())
        return;
    const auto counts = settings.value("blockMenu/usage").toMap();
    struct UsedBlock {
        QAction* action;
        qulonglong count;
    };
    std::vector<UsedBlock> ranked;
    QSet<QString> seen;
    const auto collect = [&](const auto& self, const QMenu& source) -> void {
        for (auto* action : source.actions()) {
            if (auto* submenu = action->menu()) {
                self(self, *submenu);
            } else if (const auto token = action->data().toString(); !token.isEmpty() && !seen.contains(token)) {
                seen.insert(token);
                if (const auto count = counts.value(token).toULongLong(); count > 0)
                    ranked.push_back({action, count});
            }
        }
    };
    collect(collect, menu);
    std::ranges::sort(ranked, [](const UsedBlock& first, const UsedBlock& second) {
        if (first.count != second.count)
            return first.count > second.count;
        return first.action->data().toString() < second.action->data().toString();
    });
    if (ranked.empty())
        return;
    menu.addSection(tr("Most Used"));
    for (const auto& block : ranked | std::views::take(10))
        addLibraryAction(menu, block.action->icon(), block.action->text(), block.action->data().toString());
}

void Sheet::loadRefactoredDocument(Document document)
{
    const auto selection = selectedId();
    document_ = std::move(document);
    diskRevision_ = fileRevision(path_);
    history_.clear();
    refresh(selection);
    emit blockSelected();
    emit documentChanged();
}

void Sheet::showContextMenu(const QPoint& position)
{
    const auto addSymbolActions = [this](QMenu& menu, const QString& block, const QString& field) {
        menu.addAction(tr("Find References…"), this, [this, block, field] { emit symbolRefactorRequested(block, field, false); });
        menu.addAction(field.isEmpty() ? tr("Rename Routine…") : tr("Rename Field…"), this,
            [this, block, field] { emit symbolRefactorRequested(block, field, true); });
    };
    const auto addBindingActions = [this](QMenu& menu, const QString& block, const QString& parameter) {
        menu.addAction(tr("Find References…"), this, [this, block, parameter] {
            emit bindingRefactorRequested(block, parameter, false);
        });
        menu.addAction(parameter.isEmpty() ? tr("Rename Local…") : tr("Rename Parameter…"), this, [this, block, parameter] {
            emit bindingRefactorRequested(block, parameter, true);
        });
    };
    if (auto* row = tree_->itemAt(position); row && !editingLocked_) {
        if (row->data(0, SceneParameterRole).isValid()) {
            tree_->setCurrentItem(row);
            QMenu menu(this);
            menu.addAction(icon(Icon::Text), tr("Edit Entry Parameters…"), this, [this] { emit sceneParametersRequested(); });
            if (const auto* parameter = selectedSceneParameter())
                addBindingActions(menu, row->data(0, TypeMemberOwnerRole).toString(), display(parameter->name));
            menu.exec(tree_->viewport()->mapToGlobal(position));
            return;
        }
        const auto owner = row->data(0, TypeMemberOwnerRole).toString();
        if (const auto* definition = findBlock(document_, owner.toStdString());
            definition && std::holds_alternative<Record>(definition->content)) {
            QMenu menu(this);
            addSymbolActions(menu, owner, row->data(0, TypeMemberNameRole).toString());
            menu.exec(tree_->viewport()->mapToGlobal(position));
            return;
        }
    }
    if (auto* item = tree_->itemAt(position)) {
        const int column = qMax(0, tree_->columnAt(position.x()));
        if (item->data(column, Qt::UserRole).isValid())
            tree_->setCurrentItem(item, column,
                tree_->selectionModel()->isSelected(tree_->indexAt(position)) ? QItemSelectionModel::NoUpdate :
                QItemSelectionModel::ClearAndSelect);
        else
            selectBlock(item->data(column, AddActionTargetRole).toString().toStdString());
    } else {
        selectBlock({});
    }

    QMenu menu(this);
    if (const auto* item = tree_->currentItem(); selectedBlock() && item) {
        QStringList expressions;
        for (const auto role : {OperandRole, InitializerRole})
            if (const auto value = item->data(0, role); value.isValid())
                expressions.push_back(value.toString());
        const auto trailing = item->data(0, TrailingOperandsRole).toStringList();
        for (qsizetype i = 1; i < trailing.size(); i += 2)
            expressions.push_back(trailing[i]);
        const auto addCopy = [this](QMenu& target, const QString& title, const QString& expression) {
            target.addAction(icon(Icon::Copy), title, this, [expression] { QApplication::clipboard()->setText(expression); });
        };
        if (expressions.size() == 1) {
            addCopy(menu, tr("Copy Expression"), expressions.front());
        } else if (!expressions.isEmpty()) {
            auto* choices = menu.addMenu(icon(Icon::Copy), tr("Copy Expression"));
            const QFontMetrics metrics(menu.font());
            for (const auto& expression : expressions)
                addCopy(*choices, metrics.elidedText(expression.isEmpty() ? tr("<empty>") : expression, Qt::ElideRight, 320), expression);
        }
    }
    if (editingLocked_) {
        if (canBreakAt(selectedId())) {
            const auto selected = display(selectedId());
            menu.addAction(breakpoints_.contains(selected) ? tr("Remove Breakpoint") : tr("Add Breakpoint"), this,
                [this, selected] { toggleBreakpoint(selected); });
            menu.addAction(tr("Edit Breakpoint…"), this, [this, selected] { emit breakpointEditRequested(selected); });
        }
        if (!menu.isEmpty())
            menu.exec(tree_->viewport()->mapToGlobal(position));
        return;
    }
    if (const auto* clipboard = QApplication::clipboard()->mimeData();
        clipboard && clipboard->hasFormat(storage::clipboardMimeType))
        menu.addAction(tr("Paste Blocks"), this, &Sheet::pasteBlocks);
    if (document_.kind == SheetKind::Flow)
        menu.addAction(icon(Icon::Globe), tr("Add Global Variable"), this, [this] {
            addBlock(Global{"value", Type::String, {}});
        });
    menu.addAction(icon(Icon::Comment), tr("Add Comment"), this, [this] { addBlock(Comment{"Comment"}); });
    const auto* container = selectedContainer();
    if (container && std::holds_alternative<Match>(container->content)) {
        menu.addAction(icon(Icon::Compare), tr("Add Case"), this, [this] { insertLibrary(libraryToken(BlockKind::Case)); });
    } else if (container) {
        if (!std::holds_alternative<Else>(container->content) && !std::holds_alternative<MatchArm>(container->content))
            menu.addAction(icon(Icon::Compare), tr("Add Condition"), this, &Sheet::addCondition);
        if (startsBranch(*container) || std::holds_alternative<ElseIf>(container->content)) {
            menu.addAction(icon(Icon::Compare), tr("Add Else If"), this, [this] { addBlock(ElseIf{"true"}); });
            menu.addAction(icon(Icon::Compare), tr("Add Else"), this, [this] { addBlock(Else{}); });
        }
        menu.addAction(icon(Icon::Compare), tr("Add If"), this, [this] {
            insertLibrary(libraryToken(BlockKind::If));
        });
        auto* actions = menu.addMenu(icon(Icon::Print), tr("Add Action"));
        addActionMenu(*actions);
    }
    if (document_.kind == SheetKind::Tests)
        menu.addAction(icon(Icon::Flag), tr("Add Test…"), this, [this] { insertLibrary(libraryToken(BlockKind::Test)); });
    const bool hasStart = std::ranges::any_of(document_.blocks, [](const Block& block) {
        return std::holds_alternative<ApplicationStart>(block.content);
    });
    if (!hasStart && document_.kind == SheetKind::Flow)
        menu.addAction(icon(Icon::Flag), tr("Add On Application Start"), this, [this] { addBlock(ApplicationStart{}); });
    if (const auto* block = selectedBlock()) {
        menu.addSeparator();
        const auto* event = selectedEvent(document_.blocks, block->id);
        if (std::holds_alternative<Routine>(block->content))
            addSymbolActions(menu, display(block->id), {});
        if (const auto* routine = std::get_if<Routine>(&block->content); routine && !routine->parameters.empty()) {
            auto* parameters = menu.addMenu(tr("Parameters"));
            for (const auto& parameter : routine->parameters)
                addBindingActions(*parameters->addMenu(display(parameter.name)), display(block->id), display(parameter.name));
        }
        if (const auto* call = std::get_if<Invoke>(&block->content);
            std::holds_alternative<Local>(block->content) || std::holds_alternative<Unwrap>(block->content) ||
            (call && call->declareResult))
            addBindingActions(menu, display(block->id), {});
        if (isAction(*block) || selectedIds().size() > 1)
            menu.addAction(icon(Icon::Function), tr("Extract Function…"), this, [this] { emit extractRequested(); });
        if (const auto* scene = std::get_if<Scene>(&block->content)) {
            menu.addAction(tr("Rename Scene…"), this, [this] { emit editRequested(); });
            menu.addAction(tr("Edit Entry Parameters…"), this, [this] { emit sceneParametersRequested(); });
            menu.addAction(tr("Find Scene References…"), this, [this, name = display(scene->name)] { emit sceneReferencesRequested(name); });
            const auto addPhase = [&](ScenePhase phase, Icon glyph, const QString& label) {
                if (std::ranges::none_of(block->children, [&](const Block& child) {
                    return child.content == BlockContent(phase);
                }))
                    menu.addAction(icon(glyph), label, this, [this, phase] { addBlock(phase); });
            };
            addPhase(ScenePhase::Draw, Icon::Inspect, tr("Add On Draw"));
            addPhase(ScenePhase::Suspend, Icon::Pause, tr("Add On Suspend"));
            addPhase(ScenePhase::Resume, Icon::Run, tr("Add On Resume"));
        }
        const auto* run = std::get_if<RunScenes>(&block->content);
        const auto* go = std::get_if<GoToScene>(&block->content);
        if (run || go) {
            const auto target = display(run ? run->initial : go->target);
            menu.addAction(tr("Open Target Scene"), this, [this, target] { emit openSceneRequested(target); });
            menu.addAction(tr("Find Scene References…"), this, [this, target] { emit sceneReferencesRequested(target); });
        }
        menu.addAction(tr("Cut Blocks"), this, &Sheet::cutBlocks);
        menu.addAction(tr("Copy Blocks"), this, &Sheet::copyBlocks);
        menu.addAction(tr("Duplicate Blocks"), this, &Sheet::duplicateBlocks);
        const auto label = isAction(*block) ? tr("Delete Action") :
            event && event->id != block->id ? tr("Delete Condition") : tr("Delete Block");
        auto* remove = menu.addAction(icon(Icon::Close), label, this, &Sheet::removeBlock);
        remove->setObjectName("deleteSelection");
        remove->setShortcut(QKeySequence::Delete);
    }
    if (canBreakAt(selectedId())) {
        const auto selected = display(selectedId());
        menu.addSeparator();
        menu.addAction(breakpoints_.contains(selected) ? tr("Remove Breakpoint") : tr("Add Breakpoint"), this,
            [this, selected] { toggleBreakpoint(selected); });
        menu.addAction(tr("Edit Breakpoint…"), this, [this, selected] { emit breakpointEditRequested(selected); });
    }
    menu.exec(tree_->viewport()->mapToGlobal(position));
}

void Sheet::addCondition()
{
    Document after = document_;
    if (auto* event = selectedEvent(after.blocks, selectedId()); event &&
        !std::holds_alternative<Match>(event->content) && !std::holds_alternative<MatchArm>(event->content)) {
        const auto id = storage::newId();
        event->conditions.push_back({id, Compare{"0", Comparison::Equal, "0"}, {}, {}});
        change(std::move(after), id, tr("Add condition"));
    } else {
        emit message(tr("Select an event to add a condition."));
    }
}

void Sheet::addBlock(BlockContent content)
{
    Document after = document_;
    Block block = newLibraryBlock(storage::newId(), std::move(content));
    const std::string id = block.id;
    if (const auto* phase = std::get_if<ScenePhase>(&block.content)) {
        auto* scene = findBlock(after, selectedId());
        if (!scene || !std::holds_alternative<Scene>(scene->content)) {
            emit message(tr("Select the scene header to add a phase."));
            return;
        }
        const auto position = std::ranges::find_if(scene->children, [&](const Block& child) {
            return std::get<ScenePhase>(child.content) >= *phase;
        });
        scene->children.insert(position, std::move(block));
        change(std::move(after), id, tr("Add scene phase"));
        return;
    }
    if (std::holds_alternative<ElseIf>(block.content) || std::holds_alternative<Else>(block.content)) {
        if (const auto* anchor = selectedContainer()) {
            auto placed = flow::insertBlock(document_, std::move(block), false, anchor->id, Placement::After);
            if (placed)
                change(std::move(*placed), id, tr("Add alternative"));
            else
                emit message(display(placed.error()));
        } else {
            emit message(tr("Select an If or Else If to add an alternative."));
        }
        return;
    }
    if (isAction(block) || (isNested(block) && !std::holds_alternative<Comment>(block.content))) {
        auto* parent = selectedEvent(after.blocks, selectedId());
        if (!parent) {
            auto entry = std::ranges::find_if(after.blocks, [](const Block& item) {
                return std::holds_alternative<ApplicationStart>(item.content);
            });
            if (entry == after.blocks.end()) {
                emit message(after.kind == SheetKind::Functions ? tr("Select a function before inserting actions or sub-events.") :
                    after.kind == SheetKind::Tests ? tr("Select a test before inserting actions or sub-events.") :
                    tr("Add On Application Start before inserting actions or sub-events."));
                return;
            }
            parent = &*entry;
        }
        if (std::holds_alternative<Match>(parent->content) != std::holds_alternative<MatchArm>(block.content)) {
            emit message(tr("Place cases inside Match and actions inside a case."));
            return;
        }
        auto& children = parent->children;
        const auto anchor = std::ranges::find(children, selectedId(), &Block::id);
        if (const auto* arm = std::get_if<MatchArm>(&block.content); arm && arm->pattern != "_") {
            const auto fallback = std::ranges::find_if(children, [](const Block& child) {
                const auto* candidate = std::get_if<MatchArm>(&child.content);
                return candidate && candidate->pattern == "_";
            });
            children.insert(fallback, std::move(block));
        } else if (isAction(block) && anchor != children.end() && isAction(*anchor))
            children.insert(anchor + 1, std::move(block));
        else
            children.push_back(std::move(block));
    } else {
        if (std::holds_alternative<ApplicationStart>(block.content) &&
            std::ranges::any_of(after.blocks, [](const Block& item) {
                return std::holds_alternative<ApplicationStart>(item.content);
            })) {
            emit message(tr("This sheet already contains On Application Start."));
            return;
        }
        if (isGlobal(block)) {
            const auto firstEvent = std::ranges::find_if_not(after.blocks, isGlobal);
            after.blocks.insert(firstEvent, std::move(block));
        } else {
            after.blocks.push_back(std::move(block));
        }
    }
    change(std::move(after), id, tr("Insert block"));
}

void Sheet::editBlock(BlockContent content)
{
    Document after = document_;
    const auto id = selectedId();
    if (auto* block = findBlock(after, id)) {
        block->content = std::move(content);
        change(std::move(after), id, tr("Edit block"));
    }
}

void Sheet::setExported(bool exported)
{
    auto after = document_;
    const auto selected = selectedId();
    if (auto* block = findBlock(after, selected); block && canExport(*block)) {
        block->exported = exported;
        change(std::move(after), selected, tr("Change module export"));
    }
}

void Sheet::editDetails(bool enabled, bool inverted, std::string description, std::string notes,
                        std::string accent, std::string badge)
{
    auto after = document_;
    const auto selected = selectedId();
    if (auto* block = findBlock(after, selected)) {
        block->disabled = canDisable(*block) && !enabled;
        block->inverted = canInvert(*block) && inverted;
        block->description = std::move(description);
        block->notes = std::move(notes);
        block->accent = std::move(accent);
        block->badge = std::move(badge);
        change(std::move(after), selected, tr("Edit block details"));
    }
}

void Sheet::addModuleImport(std::string path)
{
    if (document_.kind != SheetKind::Module || std::ranges::find(document_.imports, path) != document_.imports.end())
        return;
    auto after = document_;
    after.imports.push_back(std::move(path));
    change(std::move(after), selectedId(), tr("Import module"));
}

void Sheet::copyBlocks() const
{
    const auto blocks = selectedBlocks(document_, selectedIds(), true);
    if (blocks.empty())
        return;
    auto* mime = new QMimeData;
    mime->setData(storage::clipboardMimeType, storage::encodeClipboard(blocks));
    QApplication::clipboard()->setMimeData(mime);
}

void Sheet::cutBlocks()
{
    copyBlocks();
    removeBlock();
}

void Sheet::removeBlock()
{
    const auto blocks = selectedBlocks(document_, selectedIds(), true);
    auto after = document_;
    for (const auto& block : blocks)
        if (auto* siblings = siblingsFor(after.blocks, block.block.id))
            std::erase_if(*siblings, [&](const Block& item) { return item.id == block.block.id; });
    change(std::move(after), std::string{}, tr("Delete blocks"));
}

void Sheet::duplicateBlocks()
{
    const auto selection = selectedBlocks(document_, selectedIds(), true);
    auto after = document_;
    std::vector<std::string> ids;
    std::string previous;
    std::string previousCopy;
    for (const auto& item : selection) {
        auto copy = item.block;
        auto* siblings = siblingsFor(after.blocks, copy.id);
        auto anchor = std::ranges::find(*siblings, copy.id, &Block::id);
        if (isAlternative(*anchor) && !previousCopy.empty()) {
            auto preceding = anchor;
            if (preceding != siblings->begin() && (--preceding)->id == previous)
                anchor = std::ranges::find(*siblings, previousCopy, &Block::id);
        } else if (startsBranch(*anchor)) {
            while (anchor + 1 != siblings->end() && isAlternative(*(anchor + 1)))
                ++anchor;
        }
        previous = copy.id;
        assignNewIds(copy);
        distinctName(copy, *siblings);
        previousCopy = copy.id;
        ids.push_back(copy.id);
        siblings->insert(anchor + 1, std::move(copy));
    }
    change(std::move(after), std::move(ids), tr("Duplicate blocks"));
}

void Sheet::pasteBlocks()
{
    const auto* mime = QApplication::clipboard()->mimeData();
    if (!mime || !mime->hasFormat(storage::clipboardMimeType))
        return;
    auto decoded = storage::decodeClipboard(mime->data(storage::clipboardMimeType));
    if (!decoded) {
        emit message(decoded.error());
        return;
    }
    auto after = document_;
    const auto active = selectedId();
    std::string container = selectedContainer() ? selectedContainer()->id : std::string{};
    if (container.empty())
        for (const auto& block : after.blocks)
            if (std::holds_alternative<ApplicationStart>(block.content)) {
                container = block.id;
                break;
            }
    std::string lastAction, lastCondition, lastEvent, lastRoot;
    std::vector<std::string> ids;
    for (auto& item : *decoded) {
        auto& block = item.block;
        if (after.kind != SheetKind::Module)
            block.exported = false;
        assignNewIds(block);
        auto placement = Placement::After;
        auto* owner = findBlock(after, container);
        const auto* selected = findBlock(after, active);
        const bool inConditions = selected && owner &&
            std::ranges::find(owner->conditions, active, &Block::id) != owner->conditions.end();
        std::string target;
        std::string* last = &lastRoot;
        auto* names = &after.blocks;
        if (item.condition || isAction(block)) {
            last = item.condition ? &lastCondition : &lastAction;
            if (!last->empty()) {
                target = *last;
            } else if ((item.condition && inConditions) || (isAction(block) && selected && isAction(*selected))) {
                target = active;
            } else {
                target = container;
                placement = Placement::Inside;
            }
            if (owner)
                names = item.condition ? &owner->conditions : &owner->children;
        } else if (isNested(block) && !std::holds_alternative<Comment>(block.content)) {
            last = &lastEvent;
            if (!last->empty()) {
                target = *last;
            } else if (owner && isNested(*owner)) {
                target = owner->id;
                if (auto* siblings = siblingsFor(after.blocks, target)) {
                    const auto current = std::ranges::find(*siblings, target, &Block::id);
                    auto tail = current;
                    if (!isAlternative(block) && (startsBranch(*current) || isAlternative(*current))) {
                        while (tail + 1 != siblings->end() && isAlternative(*(tail + 1)))
                            ++tail;
                        target = tail->id;
                    }
                }
            } else {
                target = container;
                placement = Placement::Inside;
            }
        }
        distinctName(block, *names);
        const auto id = block.id;
        auto inserted = flow::insertBlock(std::move(after), std::move(block), item.condition, target, placement);
        if (!inserted) {
            emit message(display(inserted.error()));
            return;
        }
        after = std::move(*inserted);
        *last = id;
        ids.push_back(id);
    }
    change(std::move(after), std::move(ids), tr("Paste blocks"));
}

void Sheet::moveBlock(int delta)
{
    Document after = document_;
    const auto id = selectedId();
    if (auto* siblings = siblingsFor(after.blocks, id)) {
        const auto item = std::ranges::find(*siblings, id, &Block::id);
        const auto index = item - siblings->begin() + delta;
        if (index >= 0 && index < std::ssize(*siblings)) {
            const auto destination = siblings->begin() + index;
            if (siblings == &after.blocks && isGlobal(*item) != isGlobal(*destination)) {
                emit message(tr("Global variables stay at the top of the sheet."));
                return;
            }
            std::iter_swap(item, destination);
            change(std::move(after), id, tr("Move block"));
        }
    }
}

bool Sheet::save()
{
    if (fileRevision(path_) != diskRevision_)
        return resolveDiskChange();
    return saveCurrentDocument();
}

bool Sheet::saveCurrentDocument()
{
    if (QFileInfo(path_).isSymLink()) {
        emit message(tr("Source sheet links are unsupported."));
        return false;
    }
    const auto result = storage::write(path_, document_);
    if (!result) {
        emit message(tr("Could not save %1. %2").arg(path_, result.error()));
        return false;
    }
    diskRevision_ = fileRevision(path_);
    history_.setClean();
    return true;
}

} // namespace flow::studio
