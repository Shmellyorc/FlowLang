#include "studio/sheet.h"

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
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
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
                copyAlternatives = includeAlternatives && (follows || std::holds_alternative<Compare>(block.content));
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
    AddActionTargetRole, InitializerRole, EmptyInitializerRole, OperandRole, BreakpointRole, ExecutionRole, TypeMemberOwnerRole,
    DisabledRole
};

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
    SheetDelegate(QTreeWidget& tree, const Theme& theme)
        : QStyledItemDelegate(&tree), theme_(theme), codeFont_(QFontDatabase::systemFont(QFontDatabase::FixedFont))
    {
        codeFont_.setPixelSize(13);
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const auto kind = static_cast<CellKind>(index.data(KindRole).toInt());
        const auto height = kind == CellKind::Declaration ? 25 : kind == CellKind::Comment ? 34 : 30;
        return {QStyledItemDelegate::sizeHint(option, index).width(), height};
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
        QRect box = clip.adjusted(2, 2, -3, -2);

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
        if (index.data(ExecutionRole).toBool()) {
            background = c.condition;
            border = QColor("#d09221");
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

        if (kind == CellKind::Event) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(selected ? c.conditionSelected : c.conditionBorder);
            painter->drawRoundedRect(QRectF(shape.left() + 0.5, shape.top() + 2, 3, shape.height() - 4), 1.5, 1.5);
        }

        int left = box.left() + 9;
        if (index.data(GlyphRole).isValid()) {
            const auto glyph = static_cast<Icon>(index.data(GlyphRole).toInt());
            const QRect badge(left, box.center().y() - 9, 18, 18);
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
        }

        auto font = option.font;
        font.setBold(kind == CellKind::Comment || kind == CellKind::Event);
        painter->setFont(font);
        painter->setPen(ink);
        const auto label = index.data(LabelRole).toString();
        if (!label.isEmpty()) {
            const QRect textRect(left, box.top(), qMax(0, box.right() - left - 6), box.height());
            const QFontMetrics labelMetrics(font);
            painter->drawText(textRect, Qt::AlignVCenter,
                labelMetrics.elidedText(label, Qt::ElideRight, textRect.width()));
            left += labelMetrics.horizontalAdvance(label) + 8;
        }

        const auto code = index.data(CodeRole).toString();
        if (!code.isEmpty() && left < box.right() - 5) {
            const auto value = code.trimmed();
            painter->setFont(codeFont_);
            if (value.startsWith('"'))
                painter->setPen(c.codeString);
            else if (value == "true" || value == "false")
                painter->setPen(c.codeBoolean);
            const QRect codeRect(left, box.top(), box.right() - left - 5, box.height());
            painter->drawText(codeRect, Qt::AlignVCenter,
                QFontMetrics(codeFont_).elidedText(code, Qt::ElideRight, codeRect.width()));
            left += QFontMetrics(codeFont_).horizontalAdvance(code) + 9;
        }
        if (index.data(OperandRole).isValid() && left < box.right() - 8) {
            const auto operand = index.data(OperandRole).toString();
            const QFontMetrics metrics(codeFont_);
            const int width = qMin(box.right() - left - 4, qMax(33, metrics.horizontalAdvance(operand) + 14));
            const QRect pill(left, box.center().y() - 10, width, 20);
            painter->setFont(codeFont_);
            painter->setPen(c.conditionSelected);
            painter->setBrush(c.condition);
            painter->drawRoundedRect(pill, 8, 8);
            painter->setPen(operand.isEmpty() ? c.muted : c.text);
            painter->drawText(pill.adjusted(6, 0, -6, 0), Qt::AlignVCenter,
                metrics.elidedText(operand.isEmpty() ? QObject::tr("<empty>") : operand, Qt::ElideRight, width - 10));
        }
        if (index.data(InitializerRole).isValid() && left < box.right() - 5) {
            const auto initializer = index.data(InitializerRole).toString().trimmed();
            const QFontMetrics metrics(codeFont_);
            painter->setFont(codeFont_);
            const bool empty = index.data(EmptyInitializerRole).toBool();
            if (empty) {
                painter->setPen(c.muted);
            } else {
                painter->setPen(c.text);
                painter->drawText(QRect(left, box.top(), 18, box.height()), Qt::AlignVCenter, QStringLiteral("="));
                left += 18;
            }
            if (!empty && initializer.startsWith('"'))
                painter->setPen(c.codeString);
            else if (initializer == "true" || initializer == "false")
                painter->setPen(c.codeBoolean);
            const QRect valueRect(left, box.top(), qMax(0, box.right() - left - 5), box.height());
            painter->drawText(valueRect, Qt::AlignVCenter,
                metrics.elidedText(empty ? QObject::tr("<empty>") : initializer, Qt::ElideRight, valueRect.width()));
        }
        painter->restore();
    }

private:
    const Theme& theme_;
    QFont codeFont_;
};

class SheetTree final : public QTreeWidget {
public:
    SheetTree(const Theme& theme, Sheet& sheet) : QTreeWidget(&sheet), theme_(theme), sheet_(sheet) {}

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && event->position().x() < 14) {
            const auto row = indexAt(QPoint(viewport()->width() - 8, event->position().toPoint().y()));
            const auto block = row.data(Qt::UserRole).toString();
            if (sheet_.canBreakAt(block.toStdString())) {
                sheet_.toggleBreakpoint(block);
                event->accept();
                return;
            }
        }
        QTreeWidget::mousePressEvent(event);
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

    void drawRow(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QTreeWidget::drawRow(painter, option, index);
        const auto& c = colors(theme_);
        painter->save();
        if (index.data(EventNumberRole).isValid()) {
            painter->setPen(c.text);
            painter->drawText(QRect(13, option.rect.top(), 15, option.rect.height()), Qt::AlignCenter,
                index.data(EventNumberRole).toString());
        }
        const int y = option.rect.center().y();
        if (index.data(BreakpointRole).toBool()) {
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor("#e04b53"));
            painter->drawEllipse(QPoint(7, y), 5, 5);
        }
        if (index.data(ExecutionRole).toBool()) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor("#ecad39"));
            painter->drawPolygon(QPolygon{QPoint(1, y - 5), QPoint(12, y), QPoint(1, y + 5)});
        }
        painter->restore();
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
    QRect mark_;
};

void tag(QTreeWidgetItem& item, const std::string& id, int column = 0)
{
    item.setData(column, Qt::UserRole, display(id));
}

void markBehavior(QTreeWidgetItem& row, const Block& block)
{
    row.setData(0, DisabledRole, block.disabled);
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
    formatCell(row, 0, CellKind::Event, Icon::Compare, QObject::tr("Compare"), code);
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
    return QStringLiteral("%1: %2").arg(display(parameter.name), display(typeName(parameter.type)));
}

void showAction(QTreeWidgetItem& row, const Block& action)
{
    tag(row, action.id);
    QString label;
    QString code;
    Icon glyph = Icon::Number;
    const Global* initializer = nullptr;
    if (const auto* print = std::get_if<ConsolePrint>(&action.content)) {
        label = QObject::tr("Console.Print(");
        code = display(print->argument) + " )";
        glyph = Icon::Print;
    } else if (const auto* assignment = std::get_if<SetGlobal>(&action.content)) {
        label = QObject::tr("Set");
        code = QObject::tr("%1  ←").arg(display(assignment->name));
        row.setData(0, OperandRole, display(assignment->value));
    } else if (const auto* temporary = std::get_if<Local>(&action.content)) {
        label = QObject::tr("Local %1").arg(display(typeName(temporary->declaration.type)));
        code = display(temporary->declaration.name);
        initializer = &temporary->declaration;
        glyph = Icon::Text;
    } else if (const auto* update = std::get_if<SetVariable>(&action.content)) {
        label = display(assignmentName(update->operation));
        label[0] = label[0].toUpper();
        code = display(update->target);
        if (update->operation != AssignmentOperation::Toggle && update->operation != AssignmentOperation::Reset)
            code += update->operation == AssignmentOperation::Set ? QStringLiteral("  ←") : QObject::tr("  by");
        if (update->operation != AssignmentOperation::Toggle && update->operation != AssignmentOperation::Reset)
            row.setData(0, OperandRole, display(update->value));
    } else if (const auto* collection = std::get_if<CollectionUpdate>(&action.content)) {
        label = display(collectionOperationName(collection->operation));
        label[0] = label[0].toUpper();
        code = display(collection->collection);
        if (collection->operation == CollectionOperation::Set || collection->operation == CollectionOperation::Remove)
            code += QStringLiteral("[%1]").arg(display(collection->index));
        if (collectionUsesValue(collection->operation))
            code += QStringLiteral("  ←");
        if (collectionUsesValue(collection->operation))
            row.setData(0, OperandRole, display(collection->value));
        glyph = Icon::Panels;
    } else if (const auto* invoke = std::get_if<Invoke>(&action.content)) {
        label = QObject::tr("Call");
        QStringList arguments;
        for (const auto& argument : invoke->arguments)
            arguments.push_back(display(argument));
        code = QStringLiteral("%1(%2)").arg(display(invoke->target), arguments.join(", "));
        if (!invoke->destination.empty())
            code += QStringLiteral(" → %1").arg(display(invoke->destination));
        glyph = Icon::File;
    } else if (const auto* result = std::get_if<Return>(&action.content)) {
        label = QObject::tr("Return");
        code = display(result->value);
        glyph = Icon::Undo;
    } else {
        const bool exit = std::get<LoopControl>(action.content) == LoopControl::Break;
        label = exit ? QObject::tr("Break") : QObject::tr("Continue");
        glyph = exit ? Icon::Stop : Icon::Redo;
    }
    row.setText(0, code.isEmpty() ? label : label + " " + code);
    if (row.data(0, OperandRole).isValid())
        row.setText(0, row.text(0) + ' ' + row.data(0, OperandRole).toString());
    formatCell(row, 0, CellKind::Action, glyph, label, code);
    if (row.data(0, OperandRole).isValid())
        row.setToolTip(0, row.text(0) + '\n' + QObject::tr("Double-click to edit the value inline."));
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
    }

    Sheet& sheet_;
    Document before_;
    Document after_;
    std::vector<std::string> selectedBefore_;
    std::vector<std::string> selectedAfter_;
};

Sheet::Sheet(QString path, Document document, Theme theme, QWidget* parent)
    : QWidget(parent), path_(std::move(path)), document_(std::move(document)), theme_(theme),
      tree_(new SheetTree(theme_, *this))
{
    auto* layout = new QVBoxLayout(this);
    setObjectName("sheetPage");
    layout->setContentsMargins(17, 8, 20, 8);
    layout->addWidget(tree_);
    tree_->setObjectName("eventSheet");
    tree_->setHeaderLabel(tr("Event sheet"));
    tree_->header()->setSectionResizeMode(QHeaderView::Interactive);
    tree_->setHeaderHidden(true);
    tree_->header()->setStretchLastSection(true);
    tree_->setItemDelegate(new SheetDelegate(*tree_, theme_));
    tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tree_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree_->setSelectionBehavior(QAbstractItemView::SelectItems);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setIndentation(eventIndent);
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
        if (editingLocked_)
            return;
        if (id.empty()) {
            const auto owner = item->data(column, TypeMemberOwnerRole).toString();
            if (!owner.isEmpty()) {
                selectBlock(owner.toStdString());
                emit editRequested();
            }
            return;
        }
        if (!item->data(column, OperandRole).isValid()) {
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
                auto value = expression.toStdString();
                if (auto* collection = std::get_if<CollectionUpdate>(&content))
                    collection->value = std::move(value);
                else if (auto* update = std::get_if<SetVariable>(&content))
                    update->value = std::move(value);
                else if (auto* assignment = std::get_if<SetGlobal>(&content))
                    assignment->value = std::move(value);
                editBlock(std::move(content));
            });
    });
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int column) {
        const auto event = item->data(column, AddActionTargetRole).toString();
        if (event.isEmpty() || editingLocked_)
            return;
        const auto position = tree_->visualItemRect(item).bottomLeft()
            + QPoint(tree_->columnViewportPosition(column), 0);
        selectBlock(event.toStdString());
        QMenu menu(this);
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
    auto checked = flow::insertBlock(document_, Block{id, std::move(entry->content), {}, {}},
        entry->condition, target, placement);
    if (!checked || preview)
        return checked.has_value();

    entry = libraryFactory_(token, target, true);
    if (!entry)
        return false;
    auto inserted = flow::insertBlock(document_, Block{id, std::move(entry->content), {}, {}},
        entry->condition, target, placement);
    if (!inserted) {
        emit message(display(inserted.error()));
        return false;
    }
    change(std::move(*inserted), id, tr("Insert block"));
    emit libraryInserted();
    return true;
}

void Sheet::insertLibrary(QStringView token)
{
    if (!libraryFactory_ || editingLocked_)
        return;
    const auto previous = selectedId();
    auto entry = libraryFactory_(token, previous, true);
    if (!entry)
        return;
    if (entry->condition)
        addCondition();
    else
        addBlock(std::move(entry->content));
    if (selectedId() != previous)
        emit libraryInserted();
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
        } else if (const auto* alternative = std::get_if<ElseIf>(&block.content)) {
            row.setText(0, tr("Else If %1").arg(display(alternative->test)));
            formatCell(row, 0, CellKind::Event, Icon::Compare, tr("Else If"), display(alternative->test));
        } else if (std::holds_alternative<Else>(block.content)) {
            row.setText(0, tr("Else"));
            formatCell(row, 0, CellKind::Event, Icon::Compare, row.text(0));
        } else if (const auto* loop = std::get_if<Repeat>(&block.content)) {
            row.setText(0, tr("Repeat %1").arg(display(loop->count)));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("Repeat"), display(loop->count));
        } else if (const auto* loop = std::get_if<ForRange>(&block.content)) {
            const auto code = tr("%1 from %2 through %3  ·  step %4").arg(
                display(loop->index), display(loop->start), display(loop->end), display(loop->step));
            row.setText(0, tr("For %1").arg(code));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("For"), code);
        } else if (const auto* loop = std::get_if<While>(&block.content)) {
            row.setText(0, tr("While %1").arg(display(loop->test)));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("While"), display(loop->test));
        } else if (const auto* each = std::get_if<ForEach>(&block.content)) {
            const auto binding = each->index.empty() ? display(each->item) :
                QStringLiteral("%1, %2").arg(display(each->item), display(each->index));
            const auto code = tr("%1 in %2").arg(binding, display(each->collection));
            row.setText(0, tr("For Each %1").arg(code));
            formatCell(row, 0, CellKind::Event, Icon::Redo, tr("For Each"), code);
        } else if (const auto* group = std::get_if<Group>(&block.content)) {
            row.setText(0, display(group->name));
            formatCell(row, 0, CellKind::Event, Icon::Folder, row.text(0));
        } else if (routine) {
            const auto title = routine->owner.empty() ? tr("Function %1").arg(display(routine->name))
                : tr("Method %1.%2").arg(display(routine->owner), display(routine->name));
            row.setText(0, title);
            formatCell(row, 0, CellKind::Event, Icon::File, title,
                QStringLiteral("→ %1").arg(display(typeName(routine->result))));
        } else {
            row.setText(0, tr("On Application Start"));
            formatCell(row, 0, CellKind::Event, Icon::Flag, row.text(0));
        }
        if (!std::holds_alternative<Compare>(block.content))
            markBehavior(row, block);
        if (routine) {
            for (const auto& parameter : routine->parameters) {
                auto* child = new QTreeWidgetItem(&row);
                child->setText(0, parameterText(parameter));
                formatCell(*child, 0, CellKind::Declaration, Icon::Text, {}, child->text(0));
            }
        }
        for (const auto& condition : block.conditions) {
            auto* child = new QTreeWidgetItem(&row);
            showCondition(*child, condition);
            child->setData(0, EventNumberRole, ++eventNumber);
        }
        for (const auto& statement : block.children) {
            auto* child = new QTreeWidgetItem(&row);
            if (isAction(statement)) {
                showAction(*child, statement);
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
        auto* link = new QTreeWidgetItem(&row);
        link->setText(0, tr("+ Add action"));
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
        row->setFlags(row->flags() & ~Qt::ItemIsDragEnabled);
        formatCell(*row, 0, CellKind::Declaration, type.isEmpty() ? Icon::Number : Icon::Text, name, type);
    };
    const auto localOwner = [this](const Block& block) -> const Record* {
        const auto* method = std::get_if<Routine>(&block.content);
        if (document_.kind != SheetKind::Types || !method || method->owner.empty())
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
            row->setText(0, tr("Global %1   %2").arg(display(typeName(global->type)), display(global->name)));
            const bool empty = emptyString(*global);
            const auto initializer = empty ? tr("<empty>") : display(global->initializer);
            formatCell(*row, 0, CellKind::Declaration, Icon::Globe, tr("Global %1").arg(display(typeName(global->type))),
                       display(global->name));
            row->setFirstColumnSpanned(true);
            row->setData(0, InitializerRole, display(global->initializer));
            row->setData(0, EmptyInitializerRole, empty);
            row->setText(0, row->text(0) + (empty ? QStringLiteral(" ") : QStringLiteral(" = ")) + initializer);
            row->setToolTip(0, row->text(0));
        } else if (const auto* record = std::get_if<Record>(&block.content)) {
            const auto label = record->byValue ? tr("Value Struct %1").arg(display(record->name))
                                               : tr("Struct %1").arg(display(record->name));
            row->setText(0, label);
            formatCell(*row, 0, CellKind::Declaration, Icon::Panels, label);
            row->setFirstColumnSpanned(true);
            for (const auto& field : record->fields)
                showTypeMember(*row, block.id, display(field.name), display(typeName(field.type)));
            for (const auto& method : document_.blocks)
                if (localOwner(method) == record)
                    showEvent(showEvent, *new QTreeWidgetItem(row), method);
            row->setExpanded(!collapsed.contains(display(block.id)));
        } else if (const auto* enumeration = std::get_if<Enum>(&block.content)) {
            const auto label = tr("Enum %1").arg(display(enumeration->name));
            row->setText(0, label);
            row->setFirstColumnSpanned(true);
            formatCell(*row, 0, CellKind::Declaration, Icon::Panels, label);
            for (const auto& member : enumeration->members)
                showTypeMember(*row, block.id, display(member));
            row->setExpanded(!collapsed.contains(display(block.id)));
        } else {
            showEvent(showEvent, *row, block);
        }
    }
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

void Sheet::setBreakpoints(QSet<QString> blocks)
{
    breakpoints_ = std::move(blocks);
    updateDebugMarkers();
}

void Sheet::setExecutionBlock(QString block)
{
    if (executionBlock_ == block)
        return;
    executionBlock_ = std::move(block);
    updateDebugMarkers();
}

void Sheet::setEditingLocked(bool locked)
{
    editingLocked_ = locked;
    tree_->setDragEnabled(!locked);
    tree_->setAcceptDrops(!locked);
    tree_->viewport()->setAcceptDrops(!locked);
}

void Sheet::updateDebugMarkers()
{
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        const auto id = (*it)->data(0, Qt::UserRole).toString();
        (*it)->setData(0, BreakpointRole, breakpoints_.contains(id));
        (*it)->setData(0, ExecutionRole, !id.isEmpty() && id == executionBlock_);
    }
    tree_->viewport()->update();
}

void Sheet::setInlineChoices(QStringList choices, std::vector<CallChoices> callChoices)
{
    inlineChoices_ = std::move(choices);
    inlineCalls_ = std::move(callChoices);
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

void Sheet::change(Document after, std::vector<std::string> selection, const QString& description)
{
    if (after == document_)
        return;
    if (editingLocked_) {
        emit message(tr("Stop debugging to edit the sheet."));
        return;
    }
    if (const auto result = validate(after); !result) {
        emit message(display(result.error()));
        return;
    }
    history_.push(new SheetEdit(*this, std::move(after), std::move(selection), description));
}

void Sheet::addActionMenu(QMenu& menu)
{
    auto* standard = new QMenu(tr("Standard Library"), &menu);
    standard->setIcon(icon(Icon::File));
    QHash<QString, QMenu*> sections;
    for (const auto& entry : libraryBlocks()) {
        if (!entry.action)
            continue;
        auto* group = &menu;
        if (entry.standard) {
            const auto title = tr(entry.category);
            auto*& section = sections[title];
            if (!section)
                section = standard->addMenu(title);
            group = section;
        }
        group->addAction(icon(entry.glyph), tr(entry.title), this, [this, kind = entry.kind] {
            if (libraryFactory_)
                insertLibrary(libraryToken(kind));
            else if (auto content = makeBlock(kind))
                addBlock(std::move(*content));
        });
    }
    emit populateCallActions(menu, *standard);
    menu.addMenu(standard);
}

void Sheet::showContextMenu(const QPoint& position)
{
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
    if (editingLocked_) {
        if (canBreakAt(selectedId())) {
            const auto selected = display(selectedId());
            menu.addAction(breakpoints_.contains(selected) ? tr("Remove Breakpoint") : tr("Add Breakpoint"), this,
                [this, selected] { toggleBreakpoint(selected); });
            menu.exec(tree_->viewport()->mapToGlobal(position));
        }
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
    if (selectedEvent(document_.blocks, selectedId())) {
        if (!std::holds_alternative<Else>(selectedContainer()->content))
            menu.addAction(icon(Icon::Compare), tr("Add Condition"), this, &Sheet::addCondition);
        if (std::holds_alternative<Compare>(selectedContainer()->content) || std::holds_alternative<ElseIf>(selectedContainer()->content)) {
            menu.addAction(icon(Icon::Compare), tr("Add Else If"), this, [this] { addBlock(ElseIf{"true"}); });
            menu.addAction(icon(Icon::Compare), tr("Add Else"), this, [this] { addBlock(Else{}); });
        }
        menu.addAction(icon(Icon::Compare), tr("Add Sub-event"), this, [this] {
            addBlock(Compare{"0", Comparison::Equal, "0"});
        });
        auto* actions = menu.addMenu(icon(Icon::Print), tr("Add Action"));
        addActionMenu(*actions);
    }
    const bool hasStart = std::ranges::any_of(document_.blocks, [](const Block& block) {
        return std::holds_alternative<ApplicationStart>(block.content);
    });
    if (!hasStart && document_.kind == SheetKind::Flow)
        menu.addAction(icon(Icon::Flag), tr("Add On Application Start"), this, [this] { addBlock(ApplicationStart{}); });
    if (const auto* block = selectedBlock()) {
        menu.addSeparator();
        const auto* event = selectedEvent(document_.blocks, block->id);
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
    }
    menu.exec(tree_->viewport()->mapToGlobal(position));
}

void Sheet::addCondition()
{
    Document after = document_;
    if (auto* event = selectedEvent(after.blocks, selectedId())) {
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
    Block block{storage::newId(), std::move(content), {}};
    const std::string id = block.id;
    if (std::holds_alternative<ElseIf>(block.content) || std::holds_alternative<Else>(block.content)) {
        if (const auto* anchor = selectedContainer()) {
            auto placed = flow::insertBlock(document_, std::move(block), false, anchor->id, Placement::After);
            if (placed)
                change(std::move(*placed), id, tr("Add alternative"));
            else
                emit message(display(placed.error()));
        } else {
            emit message(tr("Select a comparison event to add an alternative."));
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
                emit message(tr("Add On Application Start before inserting actions or sub-events."));
                return;
            }
            parent = &*entry;
        }
        auto& children = parent->children;
        const auto anchor = std::ranges::find(children, selectedId(), &Block::id);
        if (isAction(block) && anchor != children.end() && isAction(*anchor))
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

void Sheet::editDetails(bool enabled, bool inverted, std::string description, std::string notes)
{
    auto after = document_;
    const auto selected = selectedId();
    if (auto* block = findBlock(after, selected)) {
        block->disabled = canDisable(*block) && !enabled;
        block->inverted = canInvert(*block) && inverted;
        block->description = std::move(description);
        block->notes = std::move(notes);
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
        } else if (std::holds_alternative<Compare>(anchor->content)) {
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
                    if (!isAlternative(block) && (std::holds_alternative<Compare>(current->content) || isAlternative(*current))) {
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
    const auto result = storage::write(path_, document_);
    if (!result) {
        emit message(tr("Could not save %1. %2").arg(path_, result.error()));
        return false;
    }
    history_.setClean();
    return true;
}

} // namespace flow::studio
