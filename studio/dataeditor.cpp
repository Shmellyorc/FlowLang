#include "studio/dataeditor.h"
#include "studio/dialog.h"
#include "document/storage.h"
#include "studio/icons.h"
#include "studio/visualdata.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDrag>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QHash>
#include <QHBoxLayout>
#include <QListWidget>
#include <QMessageBox>
#include <QMenu>
#include <QRegularExpression>
#include <QMouseEvent>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QScopeGuard>
#include <QSettings>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QShortcut>
#include <QStackedWidget>
#include <QTabBar>
#include <QUndoStack>
#include <QSplitter>
#include <QSlider>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTabWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace flow::studio {
namespace {

QString dataKindLabel(data::Kind kind)
{
    const auto source = data::kindName(kind).toUtf8();
    return QCoreApplication::translate("DataTableKind", source.constData());
}

data::Table tableTemplate(const QString& name, data::Kind kind)
{
    using enum data::Kind;
    data::Table table{name, name + "Row", "id", kind, {{"id", "string"}}, {}};
    if (kind == Weighted)
        table.columns.push_back({"weight", "f64"});
    else if (kind == Atlas)
        table.columns.insert(table.columns.end(), {{"asset", "asset"}, {"x", "i32"}, {"y", "i32"}, {"width", "i32"}, {"height", "i32"}});
    else if (kind == NinePatch)
        table.columns.insert(table.columns.end(), {{"atlas", "asset"}, {"x", "i32"}, {"y", "i32"}, {"width", "i32"},
            {"height", "i32"}, {"left", "i32"}, {"top", "i32"}, {"right", "i32"}, {"bottom", "i32"}});
    else if (kind == Animation)
        table.columns.insert(table.columns.end(), {{"clip", "string"}, {"frame", "@Atlas"}, {"seconds", "f64"}, {"loop", "bool"}});
    else if (kind == Tilemap)
        table.columns.insert(table.columns.end(), {{"x", "i64"}, {"y", "i64"}, {"tile", "@Atlas"}});
    else if (kind == RoomObjects)
        table.columns.insert(table.columns.end(), {{"room", "string"}, {"kind", "string"}, {"x", "i64"},
            {"y", "i64"}, {"width", "f64"}, {"height", "f64"}, {"targetSpawn", '@' + name + '?'}, {"value", "string"}});
    else if (kind == Curve || kind == Grid) {
        const auto axis = kind == Curve ? "f64" : "i64";
        table.columns.insert(table.columns.end(), {{"x", axis}, {"y", axis}});
    } else if (kind == Strings)
        table.columns.push_back({"en", "string"});
    else if (kind == Graph)
        table.columns.insert(table.columns.end(), {{"text", "string"}, {"next", "@" + name + "?"}});
    else
        table.columns.push_back({"label", "string"});
    return table;
}

template<class Container>
void moveRow(Container& items, int from, int to)
{
    auto first = items.begin();
    if (from < to)
        std::rotate(first + from, first + from + 1, first + to + 1);
    else
        std::rotate(first + to, first + from, first + from + 1);
}

template<class View>
class ReorderView : public View {
public:
    explicit ReorderView(QWidget* parent) : View(parent)
    {
        this->setDragEnabled(true);
        this->setAcceptDrops(true);
        this->viewport()->setAcceptDrops(true);
        this->setDragDropMode(QAbstractItemView::DragDrop);
        this->setDefaultDropAction(Qt::MoveAction);
        this->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed | QAbstractItemView::AnyKeyPressed);
    }

    std::function<void(int, int)> reorder;

protected:
    void startDrag(Qt::DropActions) override
    {
        const auto index = this->currentIndex();
        if (!index.isValid() || this->model()->rowCount() < 2 || !reorder)
            return;
        from_ = index.row();
        auto* mime = new QMimeData;
        mime->setData("application/x-flowlang-data-row", QByteArray::number(from_));
        QDrag drag(this);
        drag.setMimeData(mime);
        drag.exec(Qt::MoveAction);
        from_ = -1;
        clearIndicator();
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->source() == this && from_ >= 0)
            event->acceptProposedAction();
        else
            event->ignore();
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->source() != this || from_ < 0) {
            event->ignore();
            return;
        }
        const auto point = event->position().toPoint();
        if (point.y() < 14)
            this->verticalScrollBar()->setValue(this->verticalScrollBar()->value() - this->verticalScrollBar()->singleStep());
        else if (point.y() > this->viewport()->height() - 14)
            this->verticalScrollBar()->setValue(this->verticalScrollBar()->value() + this->verticalScrollBar()->singleStep());
        target_ = insertion(point);
        this->viewport()->update();
        event->acceptProposedAction();
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override
    {
        clearIndicator();
        event->accept();
    }

    void dropEvent(QDropEvent* event) override
    {
        if (event->source() != this || from_ < 0) {
            event->ignore();
            return;
        }
        const int before = insertion(event->position().toPoint());
        const int to = before > from_ ? before - 1 : before;
        if (to != from_)
            reorder(from_, to);
        clearIndicator();
        event->acceptProposedAction();
    }

    void paintEvent(QPaintEvent* event) override
    {
        View::paintEvent(event);
        if (target_ < 0)
            return;
        const auto row = std::min(target_, this->model()->rowCount() - 1);
        const auto rect = this->visualRect(this->model()->index(row, 0));
        const auto y = target_ == this->model()->rowCount() ? rect.bottom() + 1 : rect.top();
        QPainter painter(this->viewport());
        painter.setPen(QPen(this->palette().color(QPalette::Link), 2));
        painter.drawLine(0, y, this->viewport()->width(), y);
    }

private:
    int insertion(const QPoint& point) const
    {
        auto index = this->indexAt(point);
        if (!index.isValid())
            index = this->indexAt({5, point.y()});
        return index.isValid() ? index.row() + (point.y() > this->visualRect(index).center().y() ? 1 : 0)
                               : this->model()->rowCount();
    }

    void clearIndicator()
    {
        target_ = -1;
        this->viewport()->update();
    }

    int from_ = -1;
    int target_ = -1;
};

class Grid final : public ReorderView<QTableWidget> {
public:
    using ReorderView<QTableWidget>::ReorderView;

protected:
    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->matches(QKeySequence::Paste) && currentRow() >= 0 && currentColumn() >= 0) {
            auto source = QApplication::clipboard()->text();
            if (source.isEmpty())
                return;
            source.replace("\r\n", "\n");
            auto rows = source.split('\n');
            if (rows.size() > 1 && rows.back().isEmpty())
                rows.removeLast();
            const int firstRow = currentRow();
            const int firstField = currentColumn();
            for (int offset = 0; offset < rows.size() && firstRow + offset < rowCount(); ++offset) {
                const auto fields = rows[offset].split('\t');
                for (int field = 0; field < fields.size() && firstField + field < columnCount(); ++field)
                    item(firstRow + offset, firstField + field)->setText(fields[field]);
            }
        } else if (event->matches(QKeySequence::Copy) && !selectedRanges().isEmpty()) {
            const auto selection = selectedRanges().front();
            QStringList rows;
            for (int row = selection.topRow(); row <= selection.bottomRow(); ++row) {
                QStringList fields;
                for (int field = selection.leftColumn(); field <= selection.rightColumn(); ++field)
                    fields.append(item(row, field)->text());
                rows.append(fields.join('\t'));
            }
            QApplication::clipboard()->setText(rows.join('\n'));
        } else {
            QTableWidget::keyPressEvent(event);
        }
    }
};

class KeyBindingEditor final : public QComboBox {
public:
    explicit KeyBindingEditor(QWidget* parent) : QComboBox(parent)
    {
        setEditable(true);
        lineEdit()->installEventFilter(this);
        capture_ = lineEdit()->addAction(icon(Icon::Inspect), QLineEdit::TrailingPosition);
        capture_->setObjectName("captureInputKey");
        capture_->setToolTip(tr("Capture a key"));
        connect(capture_, &QAction::triggered, this, [this] {
            capturing_ = true;
            lineEdit()->setFocus();
            lineEdit()->selectAll();
            capture_->setToolTip(tr("Press a key to bind"));
        });
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (capturing_ && watched == lineEdit() && event->type() == QEvent::ShortcutOverride) {
            event->accept();
            return true;
        }
        if (capturing_ && watched == lineEdit() && event->type() == QEvent::KeyPress) {
            const auto key = static_cast<QKeyEvent*>(event)->key();
            const auto name = keyName(key);
            if (!name.isEmpty() && findText(name) >= 0) {
                capturing_ = false;
                setCurrentText(name);
                lineEdit()->selectAll();
                capture_->setToolTip(tr("Capture a key"));
            }
            return true;
        }
        return QComboBox::eventFilter(watched, event);
    }

private:
    static QString keyName(int key)
    {
        static const QHash<int, QString> special{
            {Qt::Key_Return, "Enter"}, {Qt::Key_Enter, "Enter"}, {Qt::Key_Space, "Space"},
            {Qt::Key_Escape, "Escape"}, {Qt::Key_Backspace, "Backspace"}, {Qt::Key_Delete, "Delete"},
            {Qt::Key_Insert, "Insert"}, {Qt::Key_PageUp, "PageUp"}, {Qt::Key_PageDown, "PageDown"},
            {Qt::Key_Apostrophe, "Apostrophe"}, {Qt::Key_Comma, "Comma"}, {Qt::Key_Minus, "Minus"},
            {Qt::Key_Period, "Period"}, {Qt::Key_Slash, "Slash"}, {Qt::Key_Semicolon, "Semicolon"},
            {Qt::Key_Equal, "Equal"}, {Qt::Key_BracketLeft, "LeftBracket"}, {Qt::Key_Backslash, "Backslash"},
            {Qt::Key_BracketRight, "RightBracket"}, {Qt::Key_QuoteLeft, "Grave"}, {Qt::Key_Print, "PrintScreen"}
        };
        static const QStringList digits{"Zero", "One", "Two", "Three", "Four", "Five", "Six", "Seven", "Eight", "Nine"};
        if (key >= Qt::Key_0 && key <= Qt::Key_9)
            return digits.at(key - Qt::Key_0);
        if (const auto found = special.constFind(key); found != special.cend())
            return *found;
        return QKeySequence(key).toString(QKeySequence::PortableText);
    }

    QAction* capture_ = nullptr;
    bool capturing_ = false;
};

class CellChoices final : public QStyledItemDelegate {
public:
    CellChoices(const data::File& file, const QListWidget& tables, QStringList assets, QObject* parent)
        : QStyledItemDelegate(parent), file_(file), tables_(tables), assets_(std::move(assets)) {}

protected:
    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const auto& source = file_.tables[std::size_t(tables_.currentRow())];
        const auto& column = source.columns[std::size_t(index.column())];
        const auto type = column.type;
        const bool layer = source.kind == data::Kind::Tilemap && column.name == "layer";
        const bool kind = source.kind == data::Kind::RoomObjects && column.name == "kind";
        const auto inputs = data::inputChoices(type);
        if (!layer && !kind && type != "bool" && type != "asset" && !type.startsWith('@') && inputs.isEmpty())
            return QStyledItemDelegate::createEditor(parent, option, index);
        auto* choices = type == "inputKey" ? new KeyBindingEditor(parent) : new QComboBox(parent);
        if (!inputs.isEmpty()) {
            choices->addItem({});
            choices->addItems(inputs);
        } else if (layer) {
            for (const auto& choice : data::effectiveLayers(source))
                choices->addItem(choice.name);
        } else if (kind) {
            choices->addItems({"spawn", "door", "pickup", "zone"});
        } else if (type == "bool") {
            choices->addItems({"false", "true"});
        } else if (type == "asset") {
            choices->addItems(assets_);
        } else {
            const bool optional = type.endsWith('?');
            if (optional)
                choices->addItem({});
            const auto target = type.mid(1, type.size() - 1 - qsizetype(optional));
            const auto table = std::ranges::find(file_.tables, target, &data::Table::name);
            if (table != file_.tables.end()) {
                const auto key = std::ranges::find(table->columns, table->key, &data::Column::name);
                if (key != table->columns.end())
                    for (const auto& row : table->rows)
                        choices->addItem(row.at(key - table->columns.begin()));
            }
        }
        choices->setEditable(true);
        choices->setInsertPolicy(QComboBox::NoInsert);
        return choices;
    }

    void setEditorData(QWidget* editor, const QModelIndex& index) const override
    {
        if (auto* choices = qobject_cast<QComboBox*>(editor))
            choices->setCurrentText(index.data(Qt::EditRole).toString());
        else
            QStyledItemDelegate::setEditorData(editor, index);
    }

    void setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override
    {
        if (const auto* choices = qobject_cast<QComboBox*>(editor))
            model->setData(index, choices->currentText(), Qt::EditRole);
        else
            QStyledItemDelegate::setModelData(editor, model, index);
    }

private:
    const data::File& file_;
    const QListWidget& tables_;
    QStringList assets_;
};

using DataRows = std::vector<QStringList>;

QStringList emptyRow(const data::Table& table)
{
    QStringList row;
    for (const auto& column : table.columns) {
        const auto type = builtinType(column.type.toStdString());
        row.append(column.type == "bool" ? "false" :
            type && *type != Type::String && *type != Type::Void ? "0" : "");
    }
    return row;
}

class ChangeRows final : public QUndoCommand {
public:
    ChangeRows(DataRows before, DataRows after, const QString& label, std::function<void(const DataRows&)> apply)
        : QUndoCommand(label), before_(std::move(before)), after_(std::move(after)), apply_(std::move(apply)) {}

    void undo() override { apply_(before_); }
    void redo() override { apply_(after_); }

private:
    DataRows before_, after_;
    std::function<void(const DataRows&)> apply_;
};

class NinePatchCanvas final : public QWidget {
public:
    explicit NinePatchCanvas(QWidget* parent) : QWidget(parent)
    {
        setMinimumHeight(320);
        setObjectName("ninePatchCanvas");
        setAccessibleName(tr("Nine-patch source and resized preview"));
    }

    void setPatch(QImage image, QRect source, QMargins margins, QString sample, QFont font,
                  QColor text, Qt::Alignment alignment, bool wrapping, int padding)
    {
        image_ = std::move(image);
        source_ = source;
        margins_ = margins;
        sample_ = std::move(sample);
        font_ = std::move(font);
        text_ = text;
        alignment_ = alignment;
        wrapping_ = wrapping;
        padding_ = padding;
        update();
    }

    void setPreviewWidth(int value) { previewWidth_ = value; update(); }
    std::function<void(QMargins)> changed;

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        const auto color = palette().color(QPalette::Text);
        painter.setPen(color);
        painter.drawText(QRect(12, 8, width() / 2 - 20, 28), Qt::AlignCenter, tr("Source slice guides"));
        painter.drawText(QRect(width() / 2, 8, width() / 2 - 8, 28), Qt::AlignCenter, tr("Resized preview"));
        if (source_.isEmpty() || image_.isNull())
            return;
        const auto guides = guideBounds();
        painter.fillRect(guides, palette().brush(QPalette::AlternateBase));
        painter.drawImage(guides, image_, source_);
        painter.setPen(QPen(palette().color(QPalette::Highlight), 1, Qt::DashLine));
        for (int edge = 0; edge < 4; ++edge) {
            const auto at = guidePosition(edge, guides);
            if (edge % 2 == 0)
                painter.drawLine(QPointF(at, guides.top()), QPointF(at, guides.bottom()));
            else
                painter.drawLine(QPointF(guides.left(), at), QPointF(guides.right(), at));
        }

        const int sampleWidth = std::min(previewWidth_, std::max(36, width() / 2 - 26));
        const auto textFlags = int(alignment_ | Qt::AlignVCenter) | (wrapping_ ? Qt::TextWordWrap : Qt::TextSingleLine);
        painter.setFont(font_);
        const auto label = painter.fontMetrics().boundingRect(QRect(0, 0, sampleWidth - 2 * padding_, 600), textFlags, sample_);
        const int sampleHeight = std::clamp(label.height() + 2 * padding_, 44, std::max(44, height() - 70));
        const QRectF sample(width() * 0.75 - sampleWidth / 2.0, 70, sampleWidth, sampleHeight);
        const auto drawEdges = [](qreal start, qreal length, int leading, int trailing) -> std::array<qreal, 4> {
            const auto scale = std::min(1.0, length / std::max(1, leading + trailing));
            return {start, start + leading * scale, start + length - trailing * scale, start + length};
        };
        const auto sx = drawEdges(source_.x(), source_.width(), margins_.left(), margins_.right());
        const auto sy = drawEdges(source_.y(), source_.height(), margins_.top(), margins_.bottom());
        const auto dx = drawEdges(sample.x(), sample.width(), margins_.left(), margins_.right());
        const auto dy = drawEdges(sample.y(), sample.height(), margins_.top(), margins_.bottom());
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                painter.drawImage(QRectF(QPointF(dx[column], dy[row]), QPointF(dx[column + 1], dy[row + 1])),
                    image_, QRectF(QPointF(sx[column], sy[row]), QPointF(sx[column + 1], sy[row + 1])));
        painter.setClipRect(sample);
        painter.setPen(text_);
        painter.drawText(sample.adjusted(padding_, padding_, -padding_, -padding_), textFlags, sample_);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        const auto guides = guideBounds();
        if (event->button() != Qt::LeftButton || source_.isEmpty() || !guides.contains(event->position()))
            return;
        qreal nearest = 9.0;
        for (int edge = 0; edge < 4; ++edge) {
            const qreal coordinate = edge % 2 == 0 ? event->position().x() : event->position().y();
            const auto distance = std::abs(coordinate - guidePosition(edge, guides));
            if (distance < nearest) {
                nearest = distance;
                edge_ = edge;
            }
        }
        original_ = margins_;
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (edge_ < 0)
            return;
        const auto guides = guideBounds();
        const auto x = qRound((event->position().x() - guides.x()) / guides.width() * source_.width());
        const auto y = qRound((event->position().y() - guides.y()) / guides.height() * source_.height());
        switch (edge_) {
        case 0: margins_.setLeft(std::clamp(x, 0, std::max(0, source_.width() - margins_.right() - 1))); break;
        case 1: margins_.setTop(std::clamp(y, 0, std::max(0, source_.height() - margins_.bottom() - 1))); break;
        case 2: margins_.setRight(std::clamp(source_.width() - x, 0, std::max(0, source_.width() - margins_.left() - 1))); break;
        case 3: margins_.setBottom(std::clamp(source_.height() - y, 0, std::max(0, source_.height() - margins_.top() - 1))); break;
        }
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (edge_ >= 0 && event->button() == Qt::LeftButton) {
            edge_ = -1;
            if (margins_ != original_ && changed)
                changed(margins_);
        }
    }

private:
    QRectF guideBounds() const
    {
        const auto size = QSizeF(source_.size()).scaled(std::max(32, width() / 2 - 30),
            std::max(32, height() - 76), Qt::KeepAspectRatio);
        return QRectF(QPointF(width() * 0.25 - size.width() / 2.0, 56), size);
    }

    qreal guidePosition(int edge, const QRectF& rect) const
    {
        switch (edge) {
        case 0: return rect.x() + rect.width() * margins_.left() / source_.width();
        case 1: return rect.y() + rect.height() * margins_.top() / source_.height();
        case 2: return rect.right() - rect.width() * margins_.right() / source_.width();
        default: return rect.bottom() - rect.height() * margins_.bottom() / source_.height();
        }
    }

    QImage image_;
    QRect source_;
    QMargins margins_, original_;
    QString sample_;
    QFont font_;
    QColor text_;
    Qt::Alignment alignment_ = Qt::AlignHCenter;
    bool wrapping_ = false;
    int padding_ = 8;
    int previewWidth_ = 270;
    int edge_ = -1;
};

class Preview final : public QWidget {
public:
    enum class Tool { Paint, Erase, Pick, Pan, RoomObjects };

    Preview(const data::File& file, VisualImages& images, QWidget* parent)
        : QWidget(parent), file_(file), images_(images)
    {
        setFocusPolicy(Qt::StrongFocus);
    }

    void showTable(const data::Table* table)
    {
        const auto name = table ? table->name : QString{};
        const auto next = table && table->kind == data::Kind::Tilemap ?
            std::optional(table->projection) : std::nullopt;
        if (tableName_ != name || projection_ != next)
            viewBounds_.reset();
        table_ = table;
        tableName_ = name;
        projection_ = next;
        update();
    }

    void setMapZoom(int percent)
    {
        zoomAt(percent, previewArea().center());
    }

    void fitMap()
    {
        viewBounds_.reset();
        pan_ = {};
        zoom_ = 100;
        if (zoomChanged)
            zoomChanged(zoom_);
        update();
    }

    Tool tool = Tool::Paint;
    QSet<QString> hiddenLayers;
    bool showObjects = true;
    std::function<void(qint64, qint64, bool, const QString&)> editObject;
    std::function<void(int)> zoomChanged;
    std::function<void()> beginTiles;
    std::function<void(qint64, qint64, bool)> editTile;
    std::function<void(qint64, qint64)> pickTile;
    std::function<void()> endTiles;

protected:
    void wheelEvent(QWheelEvent* event) override
    {
        if (!table_ || table_->kind != data::Kind::Tilemap || strokeTransform_ || panGesture_ ||
            !previewArea().contains(event->position())) {
            event->ignore();
            return;
        }
        zoomAt(canvasWheelZoom(zoom_, *event), event->position());
        event->accept();
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (!table_ || table_->kind != data::Kind::Tilemap || strokeTransform_ || panGesture_ ||
            !previewArea().contains(event->position()))
            return;
        const auto button = event->button();
        if (button != Qt::LeftButton && button != Qt::MiddleButton && button != Qt::RightButton)
            return;
        if (button == Qt::MiddleButton || (button == Qt::LeftButton && tool == Tool::Pan)) {
            panGesture_.emplace(button, event->position(), pan_, button == Qt::LeftButton);
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        const auto transform = mapTransform(previewArea());
        if (tool == Tool::RoomObjects) {
            if (button != Qt::LeftButton || !editObject)
                return;
            const bool addNew = event->modifiers().testFlag(Qt::ShiftModifier);
            QString marker;
            if (showObjects && !addNew) {
                const auto markers = roomMarkers(*table_, transform);
                // Markers are drawn in row order. Choose the name plate that is visible on top.
                for (auto entry = markers.rbegin(); entry != markers.rend(); ++entry)
                    if (entry->label.contains(event->position())) {
                        marker = entry->key;
                        break;
                    }
            }
            if (const auto cell = tileAt(transform, event->position()))
                editObject(cell->first, cell->second, addNew, marker);
            event->accept();
            return;
        }
        if (button == Qt::LeftButton && tool == Tool::Pick) {
            pickAt(event->position());
            return;
        }
        if (!beginTiles || !editTile || !endTiles)
            return;
        strokeTransform_ = transform;
        button_ = button;
        erase_ = button == Qt::RightButton || tool == Tool::Erase;
        previous_.reset();
        visited_.clear();
        beginTiles();
        extendStroke(event->position());
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (panGesture_ && event->buttons().testFlag(panGesture_->button)) {
            movePan(event->position());
        } else if (strokeTransform_ && event->buttons().testFlag(button_)) {
            extendStroke(event->position());
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (panGesture_ && panGesture_->button == event->button()) {
            movePan(event->position());
            const bool pick = !panGesture_->dragging && event->button() == Qt::MiddleButton;
            panGesture_.reset();
            unsetCursor();
            if (pick)
                pickAt(event->position());
            event->accept();
            return;
        }
        if (!strokeTransform_ || button_ != event->button())
            return;
        extendStroke(event->position());
        finishStroke();
        event->accept();
    }

    void hideEvent(QHideEvent* event) override
    {
        if (strokeTransform_)
            finishStroke();
        panGesture_.reset();
        unsetCursor();
        QWidget::hideEvent(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        if (!table_)
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(palette().color(QPalette::Text));
        using enum data::Kind;
        if (table_->rows.empty() && table_->kind != Tilemap) {
            painter.drawText(rect(), Qt::AlignCenter, tr("Add rows to see a preview."));
            return;
        }
        const auto& table = *table_;
        const auto column = [&](const QString& name) {
            return std::ranges::find(table.columns, name, &data::Column::name) - table.columns.begin();
        };
        const auto key = column(table.key);
        if (table.kind == Tilemap) {
            paintTilemap(painter, table);
            return;
        }
        if ((table.kind == Curve || table.kind == Grid) &&
            column(QStringLiteral("x")) < qsizetype(table.columns.size()) &&
            column(QStringLiteral("y")) < qsizetype(table.columns.size())) {
            std::vector<QPointF> points;
            for (const auto& row : table.rows)
                points.emplace_back(row[column(QStringLiteral("x"))].toDouble(), row[column(QStringLiteral("y"))].toDouble());
            const auto [left, right] = std::ranges::minmax(points, {}, &QPointF::x);
            const auto [bottom, top] = std::ranges::minmax(points, {}, &QPointF::y);
            const QRectF area = rect().adjusted(40, 24, -40, -28);
            painter.drawRect(area);
            const auto spanX = std::max(right.x() - left.x(), 1e-9);
            const auto spanY = std::max(top.y() - bottom.y(), 1e-9);
            const auto spot = [&](QPointF point) {
                return QPointF(area.left() + area.width() * (point.x() - left.x()) / spanX,
                    table.kind == Curve ? area.bottom() - area.height() * (point.y() - bottom.y()) / spanY :
                    area.top() + area.height() * (point.y() - bottom.y()) / spanY);
            };
            painter.setPen(QPen(palette().color(QPalette::Link), 2));
            if (table.kind == Curve) {
                std::ranges::sort(points, {}, &QPointF::x);
                QPolygonF line;
                for (auto point : points)
                    line.append(spot(point));
                painter.drawPolyline(line);
                for (const auto& p : line)
                    painter.drawEllipse(p, 3, 3);
            } else {
                for (std::size_t i = 0; i < points.size(); ++i) {
                    const auto p = spot(points[i]);
                    painter.drawRect(QRectF(p - QPointF(5, 5), QSizeF(10, 10)));
                    if (key < qsizetype(table.columns.size()))
                        painter.drawText(p + QPointF(8, -3), table.rows[i][key]);
                }
            }
        } else if (table.kind == Weighted && column(QStringLiteral("weight")) < qsizetype(table.columns.size()) &&
                   key < qsizetype(table.columns.size())) {
            const auto weight = column(QStringLiteral("weight"));
            double total = 0;
            for (const auto& row : table.rows)
                total += std::max(row[weight].toDouble(), 0.0);
            int y = 20;
            for (const auto& row : table.rows) {
                if (y + 30 > height())
                    break;
                const auto fraction = total > 0 ? std::max(row[weight].toDouble(), 0.0) / total : 0.0;
                painter.drawText(14, y + 12, row[key]);
                painter.fillRect(QRectF(150, y, std::max(width() - 225, 0) * fraction, 12), palette().color(QPalette::Link));
                painter.drawText(width() - 66, y + 12, QString::number(fraction * 100, 'f', 1) + '%');
                y += 24;
            }
        } else if (table.kind == Graph && key < qsizetype(table.columns.size())) {
            QHash<QString, QPointF> nodes;
            const auto center = QRectF(rect()).center();
            const auto radius = std::max(28, std::min(width(), height()) / 2 - 55);
            const std::size_t count = std::min<std::size_t>(table.rows.size(), 24);
            for (std::size_t i = 0; i < count; ++i) {
                const double phase = 6.283185307179586 * double(i) / double(count);
                nodes.insert(table.rows[i][key], center + QPointF(std::cos(phase) * radius, std::sin(phase) * radius));
            }
            painter.setPen(palette().color(QPalette::Link));
            for (std::size_t i = 0; i < count; ++i) {
                const auto& row = table.rows[i];
                for (std::size_t j = 0; j < table.columns.size(); ++j) {
                    const auto& type = table.columns[j].type;
                    if ((type == '@' + table.name || type == '@' + table.name + '?') && nodes.contains(row[qsizetype(j)]))
                        painter.drawLine(nodes[row[key]], nodes[row[qsizetype(j)]]);
                }
            }
            for (auto it = nodes.cbegin(); it != nodes.cend(); ++it) {
                const QRectF node(it.value() - QPointF(38, 10), QSizeF(76, 20));
                painter.fillRect(node, palette().color(QPalette::Base));
                painter.drawRect(node);
                painter.drawText(node.adjusted(4, 0, -4, 0), Qt::AlignCenter, painter.fontMetrics().elidedText(it.key(), Qt::ElideRight, 68));
            }
        } else {
            painter.drawText(rect(), Qt::AlignCenter,
                tr("%1 · %2 rows · key %3").arg(dataKindLabel(table.kind)).arg(table.rows.size()).arg(table.key));
        }
    }

private:
    static QString cell(const data::Table& table, const QStringList& row, const QString& name)
    {
        const auto field = std::ranges::find(table.columns, name, &data::Column::name);
        return field == table.columns.end() ? QString{} : row.value(field - table.columns.begin());
    }

    using TileCell = std::pair<qint64, qint64>;

    void zoomAt(int percent, QPointF anchor)
    {
        if (percent == zoom_)
            return;
        pan_ = zoomedPan(pan_, previewArea().center(), anchor, zoom_, percent);
        zoom_ = percent;
        if (zoomChanged)
            zoomChanged(zoom_);
        update();
    }

    void movePan(QPointF position)
    {
        const auto amount = position - panGesture_->start;
        panGesture_->dragging |= amount.manhattanLength() >= QApplication::startDragDistance();
        if (panGesture_->dragging) {
            pan_ = panGesture_->originalPan + amount;
            update();
        }
    }

    void pickAt(QPointF position)
    {
        if (const auto cell = tileAt(mapTransform(previewArea()), position); cell && pickTile)
            pickTile(cell->first, cell->second);
    }

    static QPointF gridPosition(const data::TileProjection& projection, QPointF world)
    {
        const auto x = world.x() / projection.width, y = world.y() / projection.height;
        return projection.isometric ? QPointF(x + y, y - x) : QPointF(x, y);
    }

    std::optional<TileCell> tileAt(const QTransform& transform, QPointF mouse) const
    {
        if (!previewArea().contains(mouse))
            return std::nullopt;
        bool invertible = false;
        const auto world = transform.inverted(&invertible).map(mouse);
        const auto grid = gridPosition(table_->projection, world);
        const auto column = std::floor(grid.x() + 0.5);
        const auto row = std::floor(grid.y() + 0.5);
        if (invertible && std::abs(column) < 9e15 && std::abs(row) < 9e15)
            return TileCell{qint64(column), qint64(row)};
        return std::nullopt;
    }

    void extendStroke(QPointF position)
    {
        const auto cell = tileAt(*strokeTransform_, position);
        if (!cell) {
            previous_.reset();
            return;
        }
        const auto [x, y] = *cell;
        const auto [lastX, lastY] = previous_.value_or(*cell);
        const qint64 distance = std::max(std::abs(x - lastX), std::abs(y - lastY));
        // At very low zoom, one screen event can jump across a huge sparse map.
        const int steps = distance > 2048 ? 1 : int(std::max<qint64>(1, distance));
        for (int i = 1; i <= steps; ++i) {
            const double portion = double(i) / steps;
            const TileCell point{qRound64(std::lerp(double(lastX), double(x), portion)),
                qRound64(std::lerp(double(lastY), double(y), portion))};
            if (visited_.insert(point).second)
                editTile(point.first, point.second, erase_);
        }
        previous_ = cell;
        update();
    }

    void finishStroke()
    {
        strokeTransform_.reset();
        previous_.reset();
        visited_.clear();
        endTiles();
        update();
    }

    QRectF previewArea() const
    {
        return QRectF(rect()).adjusted(20, 30, -20, -34);
    }

    static QPointF tileCenter(const data::TileProjection& projection, double x, double y)
    {
        return projection.isometric ? QPointF((x - y) * projection.width / 2, (x + y) * projection.height / 2)
            : QPointF(x * projection.width, y * projection.height);
    }

    static QPointF tileCenter(const data::Table& table, const QStringList& row)
    {
        return tileCenter(table.projection, cell(table, row, "x").toDouble(), cell(table, row, "y").toDouble());
    }

    QTransform mapTransform(const QRectF& area)
    {
        const auto& projection = table_->projection;
        const QSizeF tile(projection.width, projection.height);
        if (!viewBounds_) {
            const QRectF footprint(QPointF(-tile.width(), -tile.height()) / 2, tile);
            auto bounds = footprint;
            for (const auto& row : table_->rows)
                bounds = bounds.united(footprint.translated(tileCenter(*table_, row)));
            bounds.adjust(-tile.width(), -tile.height(), tile.width(), tile.height());
            viewBounds_ = bounds;
        }
        const auto& bounds = *viewBounds_;
        const auto scale = std::min({area.width() / bounds.width(), area.height() / bounds.height(), 6.0}) * (zoom_ / 100.0);
        QTransform transform;
        transform.translate(area.center().x() + pan_.x(), area.center().y() + pan_.y());
        transform.scale(scale, scale);
        transform.translate(-bounds.center().x(), -bounds.center().y());
        return transform;
    }

    void paintTilemap(QPainter& painter, const data::Table& table)
    {
        const QRectF area = previewArea();
        if (area.isEmpty())
            return;
        const auto& projection = table.projection;
        const QSizeF tile(projection.width, projection.height);
        const QRectF footprint(QPointF(-tile.width(), -tile.height()) / 2, tile);
        const auto transform = strokeTransform_ ? *strokeTransform_ : mapTransform(area);
        const auto shape = [&](const QRectF& dest) {
            return projection.isometric ? QPolygonF{QPointF(dest.center().x(), dest.top()),
                QPointF(dest.right(), dest.center().y()), QPointF(dest.center().x(), dest.bottom()),
                QPointF(dest.left(), dest.center().y())} : QPolygonF(dest);
        };
        painter.fillRect(area, palette().brush(QPalette::Base));
        painter.save();
        painter.setClipRect(area);
        painter.setTransform(transform);
        QPen guide(palette().color(QPalette::Mid));
        guide.setCosmetic(true);
        painter.setPen(guide);
        painter.setBrush(Qt::NoBrush);
        const auto world = transform.inverted().mapRect(area);
        const QPolygonF corners{gridPosition(projection, world.topLeft()), gridPosition(projection, world.topRight()),
            gridPosition(projection, world.bottomLeft()), gridPosition(projection, world.bottomRight())};
        const auto cells = corners.boundingRect().adjusted(-1, -1, 1, 1);
        if (cells.width() < 70 && cells.height() < 70 && std::abs(cells.center().x()) < 9e15 &&
            std::abs(cells.center().y()) < 9e15) {
            const auto endX = qint64(std::ceil(cells.right())), endY = qint64(std::ceil(cells.bottom()));
            for (auto y = qint64(std::floor(cells.top())); y <= endY; ++y)
                for (auto x = qint64(std::floor(cells.left())); x <= endX; ++x)
                    painter.drawPolygon(shape(footprint.translated(tileCenter(projection, double(x), double(y)))));
        }
        QHash<QString, VisualFrame> visible;
        const auto* atlas = frameAtlas(file_, table, "tile");
        const auto layerColumn = visualColumn(table, "layer");
        for (const auto& layer : data::effectiveLayers(table)) {
            if (hiddenLayers.contains(layer.name))
                continue;
            for (const auto& row : table.rows) {
                if (layerColumn >= 0 && row.value(layerColumn) != layer.name)
                    continue;
                const auto dest = footprint.translated(tileCenter(table, row));
                if (!world.intersects(dest))
                    continue;
                if (layer.role == data::LayerRole::Collision) {
                    QColor warning("#e05251");
                    warning.setAlpha(165);
                    painter.setBrush(QBrush(warning, Qt::BDiagPattern));
                    painter.drawPolygon(shape(dest));
                    continue;
                }
                const auto key = cell(table, row, "tile");
                if (!visible.contains(key))
                    visible.insert(key, images_.resolve(atlas, key));
                const auto sprite = visible.value(key);
                if (!sprite.image.isNull() && sprite.source.isValid()) {
                    painter.drawImage(dest, sprite.image, sprite.source);
                } else {
                    painter.setBrush(palette().color(QPalette::AlternateBase));
                    painter.drawPolygon(shape(dest));
                }
            }
        }
        painter.restore();
        if (showObjects)
            paintRoomObjects(painter, table, transform, area);
        painter.drawText(QRectF(0, area.bottom(), width(), 34), Qt::AlignCenter,
            tr("%1 · %2 × %3 tile footprint").arg(projection.isometric ? tr("Isometric") : tr("Rectangular"))
                .arg(projection.width).arg(projection.height));
    }

    struct RoomMarker {
        QString key;
        QColor accent;
        QPointF point;
        QRectF extent;
        QRectF label;
    };

    std::vector<RoomMarker> roomMarkers(const data::Table& map, const QTransform& transform) const
    {
        const auto* objects = data::roomObjects(file_, map);
        if (!objects)
            return {};
        std::vector<RoomMarker> markers;
        std::map<TileCell, int> labelRows;
        const QFontMetrics metrics(font());
        for (const auto& row : objects->rows) {
            if (cell(*objects, row, "room") != map.projection.room)
                continue;
            const TileCell tile{cell(*objects, row, "x").toLongLong(), cell(*objects, row, "y").toLongLong()};
            const auto center = tileCenter(map.projection, double(tile.first), double(tile.second));
            const auto point = transform.map(center);
            const auto kind = cell(*objects, row, "kind");
            const QColor accent = kind == "door" ? QColor("#e49b32") : kind == "spawn" ? QColor("#35b972") :
                kind == "pickup" ? QColor("#bb6ee6") : QColor("#3eaae2");
            const QSizeF extent(cell(*objects, row, "width").toDouble(), cell(*objects, row, "height").toDouble());
            const auto key = cell(*objects, row, objects->key);
            const auto label = QRectF(point + QPointF(10, -11 + 22 * labelRows[tile]++),
                QSizeF(metrics.horizontalAdvance(key) + 10, 20));
            markers.push_back({key, accent, point,
                transform.mapRect(QRectF(center - QPointF(extent.width(), extent.height()) / 2, extent)), label});
        }
        return markers;
    }

    void paintRoomObjects(QPainter& painter, const data::Table& map, const QTransform& transform, QRectF area)
    {
        painter.save();
        painter.setClipRect(area);
        const auto markers = roomMarkers(map, transform);
        for (const auto& marker : markers) {
            painter.setPen(QPen(marker.accent, 1, Qt::DashLine));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(marker.extent);
            painter.setPen(QPen(marker.accent, 2));
            painter.setBrush(palette().color(QPalette::Base));
            painter.drawEllipse(marker.point, 7, 7);
        }
        for (const auto& marker : markers) {
            painter.setPen(QPen(marker.accent, 2));
            painter.setBrush(palette().color(QPalette::Base));
            painter.drawRoundedRect(marker.label, 3, 3);
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(marker.label, Qt::AlignCenter, marker.key);
        }
        painter.restore();
    }

    const data::File& file_;
    VisualImages& images_;
    const data::Table* table_ = nullptr;
    QString tableName_;
    std::optional<data::TileProjection> projection_;
    std::optional<QRectF> viewBounds_;
    int zoom_ = 100;
    QPointF pan_;
    struct PanGesture {
        Qt::MouseButton button;
        QPointF start;
        QPointF originalPan;
        bool dragging;
    };
    std::optional<PanGesture> panGesture_;
    std::optional<QTransform> strokeTransform_;
    std::optional<TileCell> previous_;
    std::set<TileCell> visited_;
    Qt::MouseButton button_ = Qt::NoButton;
    bool erase_ = false;
};

bool editSchema(QWidget& parent, data::Table& table, const data::File& file, const QStringList& scenes)
{
    StudioDialog dialog(&parent);
    dialog.setWindowTitle(QObject::tr("Table Schema"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* rowType = new QLineEdit(table.rowType, &dialog);
    auto* key = new QLineEdit(table.key, &dialog);
    form->addRow(QObject::tr("Row type"), rowType);
    form->addRow(QObject::tr("Key column"), key);
    auto* fallback = new QComboBox(&dialog);
    if (table.kind == data::Kind::Strings) {
        fallback->setEditable(true);
        fallback->addItem({});
        fallback->addItems(data::translationLocales(table));
        fallback->setCurrentText(table.fallbackLocale);
        fallback->setObjectName("dataFallbackLanguage");
        form->addRow(QObject::tr("Fallback language"), fallback);
    } else {
        fallback->hide();
    }
    auto* projection = new QComboBox(&dialog);
    auto* width = new QSpinBox(&dialog);
    auto* height = new QSpinBox(&dialog);
    auto* room = new QComboBox(&dialog);
    auto* objects = new QComboBox(&dialog);
    if (table.kind == data::Kind::Tilemap) {
        projection->addItems({QObject::tr("Rectangular"), QObject::tr("Isometric")});
        projection->setCurrentIndex(table.projection.isometric ? 1 : 0);
        width->setRange(1, std::numeric_limits<int>::max());
        height->setRange(1, std::numeric_limits<int>::max());
        width->setValue(table.projection.width);
        height->setValue(table.projection.height);
        form->addRow(QObject::tr("Projection"), projection);
        form->addRow(QObject::tr("Tile width"), width);
        form->addRow(QObject::tr("Tile height"), height);
        room->setObjectName("tilemapScene");
        room->setEditable(true);
        room->addItem({});
        room->addItems(scenes);
        room->setCurrentText(table.projection.room);
        objects->setObjectName("tilemapObjectsTable");
        objects->addItem({});
        for (const auto& candidate : file.tables)
            if (candidate.kind == data::Kind::RoomObjects)
                objects->addItem(candidate.name);
        objects->setCurrentText(table.projection.objects);
        form->addRow(QObject::tr("Scene"), room);
        form->addRow(QObject::tr("Room objects"), objects);
    } else {
        room->hide();
        objects->hide();
        projection->hide();
        width->hide();
        height->hide();
    }
    layout->addLayout(form);
    auto* fields = new ReorderView<QTableWidget>(&dialog);
    fields->setObjectName("dataSchemaFields");
    fields->setColumnCount(2);
    fields->setHorizontalHeaderLabels({QObject::tr("Column"), QObject::tr("Type")});
    fields->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    fields->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(fields);
    const auto add = [&](const data::Column& field, int source) {
        const int row = fields->rowCount();
        fields->insertRow(row);
        auto* name = new QTableWidgetItem(field.name);
        name->setData(Qt::UserRole, source);
        fields->setItem(row, 0, name);
        auto* type = new QComboBox(fields);
        type->setEditable(true);
        type->addItems({"string", "bool", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64", "asset", "inputKey", "gamepadButton", "gamepadAxis"});
        for (const auto& target : file.tables)
            type->addItems({'@' + target.name, '@' + target.name + '?'});
        type->setCurrentText(field.type);
        fields->setCellWidget(row, 1, type);
    };
    for (std::size_t i = 0; i < table.columns.size(); ++i)
        add(table.columns[i], int(i));
    fields->reorder = [&, fields](int from, int to) {
        std::vector<std::pair<data::Column, int>> rows;
        for (int row = 0; row < fields->rowCount(); ++row) {
            const auto* item = fields->item(row, 0);
            const auto* type = qobject_cast<QComboBox*>(fields->cellWidget(row, 1));
            rows.push_back({{item->text(), type->currentText()}, item->data(Qt::UserRole).toInt()});
        }
        moveRow(rows, from, to);
        fields->setRowCount(0);
        for (const auto& [field, source] : rows)
            add(field, source);
        fields->setCurrentCell(to, 0);
    };
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* append = buttons->addButton(QObject::tr("Add Column"), QDialogButtonBox::ActionRole);
    auto* remove = buttons->addButton(QObject::tr("Remove Column"), QDialogButtonBox::ActionRole);
    QObject::connect(append, &QPushButton::clicked, &dialog, [&] { add({{}, "string"}, -1); });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (fields->currentRow() >= 0)
            fields->removeRow(fields->currentRow());
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(580, 390);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    const auto previous = table.rows;
    table.columns.clear();
    table.rowType = rowType->text().trimmed();
    table.key = key->text().trimmed();
    if (table.kind == data::Kind::Strings)
        table.fallbackLocale = fallback->currentText().trimmed();
    if (table.kind == data::Kind::Tilemap)
        table.projection = {projection->currentIndex() == 1, width->value(), height->value(),
            room->currentText().trimmed(), objects->currentText()};
    for (auto& row : table.rows)
        row.clear();
    for (int i = 0; i < fields->rowCount(); ++i) {
        const auto old = fields->item(i, 0)->data(Qt::UserRole).toInt();
        const auto name = fields->item(i, 0)->text().trimmed();
        table.columns.push_back({name, qobject_cast<QComboBox*>(fields->cellWidget(i, 1))->currentText().trimmed()});
        for (std::size_t row = 0; row < table.rows.size(); ++row)
            table.rows[row].append(old >= 0 ? previous[row].value(old) : QString{});
    }
    return true;
}

bool editLayers(QWidget& parent, data::Table& map)
{
    StudioDialog dialog(&parent);
    dialog.setObjectName("tilemapLayersDialog");
    dialog.setWindowTitle(QObject::tr("Tilemap Layers"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* rows = new ReorderView<QTableWidget>(&dialog);
    rows->setObjectName("tilemapLayerRows");
    rows->setColumnCount(2);
    rows->setHorizontalHeaderLabels({QObject::tr("Name"), QObject::tr("Role")});
    rows->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    rows->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(rows);
    auto* status = new QLabel(&dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    struct Entry {
        QString original;
        data::TileLayer layer;
    };
    const auto insert = [&](const Entry& entry) {
        const auto row = rows->rowCount();
        rows->insertRow(row);
        auto* name = new QTableWidgetItem(entry.layer.name);
        name->setData(Qt::UserRole, entry.original);
        rows->setItem(row, 0, name);
        auto* role = new QComboBox(rows);
        for (const auto candidate : {data::LayerRole::Ground, data::LayerRole::Decoration, data::LayerRole::Collision})
            role->addItem(data::layerRoleName(candidate));
        role->setCurrentIndex(int(entry.layer.role));
        rows->setCellWidget(row, 1, role);
    };
    const auto collect = [&] {
        std::vector<Entry> entries;
        for (int row = 0; row < rows->rowCount(); ++row)
            entries.push_back({rows->item(row, 0)->data(Qt::UserRole).toString(), {rows->item(row, 0)->text().trimmed(),
                data::LayerRole(qobject_cast<QComboBox*>(rows->cellWidget(row, 1))->currentIndex())}});
        return entries;
    };
    for (const auto& layer : data::effectiveLayers(map))
        insert({layer.name, layer});
    rows->reorder = [&](int from, int to) {
        auto entries = collect();
        moveRow(entries, from, to);
        rows->setRowCount(0);
        for (const auto& entry : entries)
            insert(entry);
        rows->setCurrentCell(to, 0);
    };
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* add = buttons->addButton(QObject::tr("Add Layer"), QDialogButtonBox::ActionRole);
    add->setObjectName("addTilemapLayer");
    auto* remove = buttons->addButton(QObject::tr("Remove Layer"), QDialogButtonBox::ActionRole);
    QObject::connect(add, &QPushButton::clicked, &dialog, [&] {
        insert({{}, {QObject::tr("Layer %1").arg(rows->rowCount() + 1), data::LayerRole::Decoration}});
        rows->setCurrentCell(rows->rowCount() - 1, 0);
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (rows->currentRow() >= 0)
            rows->removeRow(rows->currentRow());
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto entries = collect();
        QSet<QString> names;
        QHash<QString, QString> renamed;
        std::vector<data::TileLayer> layers;
        for (const auto& entry : entries) {
            if (entry.layer.name.isEmpty() || names.contains(entry.layer.name)) {
                status->setText(QObject::tr("Use distinct, nonempty layer names."));
                return;
            }
            names.insert(entry.layer.name);
            if (!entry.original.isEmpty())
                renamed.insert(entry.original, entry.layer.name);
            layers.push_back(entry.layer);
        }
        if (layers.empty()) {
            status->setText(QObject::tr("Keep at least one layer."));
            return;
        }
        const auto column = visualColumn(map, "layer");
        const auto primary = data::effectiveLayers(map).front().name;
        auto tiles = map.rows;
        for (auto& tile : tiles) {
            const auto old = column >= 0 ? tile.value(column) : primary;
            if (!renamed.contains(old)) {
                status->setText(QObject::tr("Erase the tiles on %1 before removing that layer.").arg(old));
                return;
            }
            if (column >= 0)
                tile[column] = renamed.value(old);
            else
                tile.append(renamed.value(old));
        }
        if (column < 0)
            map.columns.push_back({"layer", "string"});
        map.rows = std::move(tiles);
        map.layers = std::move(layers);
        dialog.accept();
    });
    layout->addWidget(buttons);
    dialog.resize(520, 350);
    return dialog.exec() == QDialog::Accepted;
}

std::optional<DataRows> editRoomObject(QWidget& parent, const data::Table& objects, const QString& room,
    qint64 x, qint64 y, bool addNew, const QString& marker)
{
    const auto id = visualColumn(objects, objects.key), scene = visualColumn(objects, "room");
    const auto kind = visualColumn(objects, "kind"), column = visualColumn(objects, "x"), line = visualColumn(objects, "y");
    const auto width = visualColumn(objects, "width"), height = visualColumn(objects, "height");
    const auto target = visualColumn(objects, "targetSpawn"), value = visualColumn(objects, "value");
    if (std::min({id, scene, kind, column, line, width, height, target}) < 0)
        return std::nullopt;

    auto rows = objects.rows;
    std::vector<std::size_t> hits;
    if (!addNew)
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i][scene] == room && (marker.isEmpty() ?
                rows[i][column].toLongLong() == x && rows[i][line].toLongLong() == y : rows[i][id] == marker))
                hits.push_back(i);
    if (!marker.isEmpty() && hits.empty())
        return std::nullopt;
    if (hits.size() > 1) {
        QStringList names;
        for (const auto index : hits)
            names.append(rows[index][id]);
        bool confirmed = false;
        const auto name = QInputDialog::getItem(&parent, QObject::tr("Room Objects"), QObject::tr("Object"),
            names, 0, false, &confirmed);
        if (!confirmed)
            return std::nullopt;
        const auto selected = names.indexOf(name);
        if (selected < 0)
            return std::nullopt;
        hits = {hits[std::size_t(selected)]};
    }
    const bool existing = !hits.empty();
    const auto index = existing ? hits.front() : rows.size();
    auto row = existing ? rows[index] : emptyRow(objects);

    StudioDialog dialog(&parent);
    dialog.setObjectName("roomObjectDialog");
    dialog.setWindowTitle(existing ? QObject::tr("Edit Room Object") : QObject::tr("Place Room Object"));
    auto* form = new QFormLayout(&dialog);
    auto* name = new QLineEdit(row[id], &dialog);
    name->setObjectName("roomObjectName");
    auto* type = new QComboBox(&dialog);
    type->setObjectName("roomObjectKind");
    for (const auto& [label, key] : std::array<std::pair<QString, QString>, 4>{{
            {QObject::tr("Spawn"), "spawn"}, {QObject::tr("Door"), "door"},
            {QObject::tr("Pickup"), "pickup"}, {QObject::tr("Zone"), "zone"}}})
        type->addItem(label, key);
    type->setCurrentIndex(std::max(0, type->findData(row[kind])));
    auto* columnValue = new QLineEdit(existing ? row[column] : QString::number(x), &dialog);
    auto* rowValue = new QLineEdit(existing ? row[line] : QString::number(y), &dialog);
    columnValue->setObjectName("roomObjectX");
    rowValue->setObjectName("roomObjectY");
    auto* wide = new QDoubleSpinBox(&dialog);
    auto* high = new QDoubleSpinBox(&dialog);
    for (auto* dimension : {wide, high}) {
        dimension->setDecimals(3);
        dimension->setRange(0.001, 1000000000);
    }
    wide->setValue(existing ? row[width].toDouble() : 32);
    high->setValue(existing ? row[height].toDouble() : 32);
    auto* spawn = new QComboBox(&dialog);
    spawn->setObjectName("roomObjectTargetSpawn");
    spawn->addItem(QObject::tr("Choose a spawn point"), QString{});
    for (const auto& candidate : rows)
        if (candidate[kind] == "spawn" && (!existing || candidate[id] != row[id]))
            spawn->addItem(QStringLiteral("%1 / %2").arg(candidate[scene], candidate[id]), candidate[id]);
    if (!row[target].isEmpty() && spawn->findData(row[target]) < 0)
        spawn->addItem(QObject::tr("Missing spawn: %1").arg(row[target]), row[target]);
    spawn->setCurrentIndex(std::max(0, spawn->findData(row[target])));
    const auto showTarget = [type, spawn] { spawn->setEnabled(type->currentData() == "door"); };
    QObject::connect(type, &QComboBox::currentIndexChanged, &dialog, showTarget);
    showTarget();
    auto* metadata = new QLineEdit(value >= 0 ? row[value] : QString{}, &dialog);

    form->addRow(QObject::tr("Scene"), new QLabel(room, &dialog));
    form->addRow(QObject::tr("Name"), name);
    form->addRow(QObject::tr("Kind"), type);
    form->addRow(QObject::tr("Cell X"), columnValue);
    form->addRow(QObject::tr("Cell Y"), rowValue);
    form->addRow(QObject::tr("World width"), wide);
    form->addRow(QObject::tr("World height"), high);
    form->addRow(QObject::tr("Target spawn"), spawn);
    if (value >= 0)
        form->addRow(QObject::tr("Value"), metadata);
    else
        metadata->hide();
    auto* status = new QLabel(&dialog);
    status->setWordWrap(true);
    form->addRow(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    if (existing) {
        auto* remove = buttons->addButton(QObject::tr("Remove Object"), QDialogButtonBox::ActionRole);
        QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
            rows.erase(rows.begin() + index);
            dialog.accept();
        });
    }
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto entered = name->text().trimmed();
        const auto typeName = type->currentData().toString();
        const auto destination = spawn->currentData().toString();
        bool xOk = false, yOk = false;
        const auto px = columnValue->text().toLongLong(&xOk), py = rowValue->text().toLongLong(&yOk);
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (i != index && rows[i][id] == entered) {
                status->setText(QObject::tr("That object name already exists."));
                return;
            }
        if (entered.isEmpty() || !xOk || !yOk || (typeName == "door" && destination.isEmpty())) {
            status->setText(QObject::tr("Enter a name and integer cells. Doors also need a target spawn."));
            return;
        }
        const auto previous = row[id];
        row[id] = entered;
        row[scene] = room;
        row[kind] = typeName;
        row[column] = QString::number(px);
        row[line] = QString::number(py);
        row[width] = QString::number(wide->value());
        row[height] = QString::number(high->value());
        row[target] = typeName == "door" ? destination : QString{};
        if (value >= 0)
            row[value] = metadata->text();
        if (existing) {
            rows[index] = row;
            if (previous != entered)
                for (auto& other : rows)
                    if (other[target] == previous)
                        other[target] = entered;
        } else {
            rows.push_back(row);
        }
        dialog.accept();
    });
    dialog.resize(510, 380);
    return dialog.exec() == QDialog::Accepted ? std::optional(std::move(rows)) : std::nullopt;
}


} // namespace

std::pair<QString, int> dataProblemLocation(QStringView message)
{
    static const QRegularExpression location(QStringLiteral(R"(^([A-Za-z_][A-Za-z0-9_]*)\. (?:Row (\d+)\b)?)"));
    const auto match = location.matchView(message);
    return {match.captured(1), match.captured(2).isEmpty() ? -1 : match.captured(2).toInt() - 1};
}

data::File newDataFile(const QString& name)
{
    return {QString::fromStdString(storage::newId()), name, {tableTemplate(QStringLiteral("Entries"), data::Kind::Table)}};
}

bool editDataFile(QWidget* parent, const QString& filePath, const QString& projectFolder, data::File file,
    const QStringList& assets, const QStringList& scenes, bool create, const QString& initialTable, int initialRow)
{
    VisualImages images(projectFolder);
    QUndoStack history;
    history.setUndoLimit(64);
    StudioDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Data Tables · %1").arg(file.name));
    dialog.setWindowFlag(Qt::WindowMaximizeButtonHint, true);
    dialog.setSizeGripEnabled(true);
    QSettings settings;
    auto* layout = new QVBoxLayout(&dialog);
    auto* split = visualSplitter("dataWorkspaceSplit", &dialog);
    auto* side = new QWidget(split);
    auto* sideLayout = new QVBoxLayout(side);
    auto* tables = new ReorderView<QListWidget>(side);
    tables->setObjectName("dataTables");
    sideLayout->addWidget(tables);
    auto* addTable = new QPushButton(icon(Icon::Add), QObject::tr("Add Table"), side);
    addTable->setObjectName("openAddDataTable");
    auto* removeTable = new QPushButton(QObject::tr("Remove Table"), side);
    sideLayout->addWidget(addTable);
    sideLayout->addWidget(removeTable);
    auto* tabs = new QTabWidget(split);
    auto* grid = new Grid(tabs);
    grid->setObjectName("dataGrid");
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    grid->horizontalHeader()->setDefaultSectionSize(160);
    grid->horizontalHeader()->setStretchLastSection(true);
    grid->setItemDelegate(new CellChoices(file, *tables, assets, grid));
    tabs->setObjectName("dataEditorTabs");
    tabs->addTab(grid, QObject::tr("Data"));
    auto* visual = new QStackedWidget(tabs);
    auto* atlasEditor = new AtlasEditor(images, assets, visual);
    auto* clipEditor = new ClipEditor(images, visual);
    auto* patchesPage = new QWidget(visual);
    auto* patchesLayout = new QVBoxLayout(patchesPage);
    auto* patchPicker = new QComboBox(patchesPage);
    patchPicker->setObjectName("ninePatchPicker");
    auto* viewWidth = new QSlider(Qt::Horizontal, patchesPage);
    viewWidth->setObjectName("ninePatchPreviewWidth");
    viewWidth->setRange(72, 560);
    viewWidth->setValue(270);
    auto* patchForm = new QFormLayout;
    patchForm->addRow(QObject::tr("Patch"), patchPicker);
    patchForm->addRow(QObject::tr("Preview width"), viewWidth);
    patchesLayout->addLayout(patchForm);
    auto* patchCanvas = new NinePatchCanvas(patchesPage);
    patchesLayout->addWidget(patchCanvas, 1);
    QObject::connect(viewWidth, &QSlider::valueChanged, patchCanvas, &NinePatchCanvas::setPreviewWidth);
    visual->addWidget(patchesPage);

    auto* mapPage = new QWidget(visual);
    auto* mapLayout = new QVBoxLayout(mapPage);
    auto* tileTools = new QWidget(mapPage);
    auto* tools = new QHBoxLayout(tileTools);
    tools->setContentsMargins(0, 0, 0, 0);
    auto* tileTool = new QButtonGroup(tileTools);
    const std::array toolSpecs{
        std::tuple{Icon::Pencil, "Paint", "tilePaint"},
        std::tuple{Icon::Eraser, "Erase", "tileErase"},
        std::tuple{Icon::Dropper, "Pick Tile", "tilePick"},
        std::tuple{Icon::Hand, "Pan", "tilePan"},
        std::tuple{Icon::Flag, "Room Objects", "tileObjects"}};
    for (int i = 0; i < int(toolSpecs.size()); ++i) {
        const auto& [glyph, label, name] = toolSpecs[i];
        auto* button = visualButton(tileTools, glyph, QObject::tr(label), name);
        button->setCheckable(true);
        tileTool->addButton(button, i);
        tools->addWidget(button);
    }
    tileTool->button(0)->setChecked(true);
    auto* mapZoom = new QSpinBox(tileTools);
    mapZoom->setObjectName("tilemapZoom");
    mapZoom->setAccessibleName(QObject::tr("Tilemap zoom"));
    mapZoom->setRange(10, 800);
    mapZoom->setSingleStep(25);
    mapZoom->setValue(100);
    mapZoom->setSuffix("%");
    tools->addSpacing(8);
    tools->addWidget(mapZoom);
    auto* fitMap = new QPushButton(icon(Icon::Fit), QObject::tr("Fit"), tileTools);
    tools->addWidget(fitMap);
    tools->addStretch();
    auto* editLayer = new QPushButton(icon(Icon::Panels), QObject::tr("Edit Layers…"), tileTools);
    editLayer->setObjectName("editTilemapLayers");
    auto* tileSettings = new QPushButton(icon(Icon::Settings), QObject::tr("Tilemap Settings…"), tileTools);
    tools->addWidget(editLayer);
    tools->addWidget(tileSettings);
    mapLayout->addWidget(tileTools);
    auto* mapBody = visualSplitter("tilemapWorkspaceSplit", mapPage);
    auto* tilePalettePane = new QWidget(mapBody);
    auto* paletteLayout = new QVBoxLayout(tilePalettePane);
    paletteLayout->setContentsMargins(0, 0, 0, 0);
    auto* tileSearch = frameSearch("tileFrameSearch", tilePalettePane);
    paletteLayout->addWidget(tileSearch);
    auto* tilePalette = new QListWidget(tilePalettePane);
    tilePalette->setObjectName("dataTilePalette");
    tilePalette->setAccessibleName(QObject::tr("Tile palette"));
    tilePalette->setViewMode(QListView::IconMode);
    tilePalette->setMovement(QListView::Static);
    configureThumbnails(*tilePalette, {42, 42}, 102, 1);
    tilePalette->setSpacing(2);
    tilePalette->setResizeMode(QListView::Adjust);
    tilePalette->setUniformItemSizes(true);
    tilePalettePane->setMinimumWidth(124);
    paletteLayout->addWidget(tilePalette, 1);
    mapBody->addWidget(tilePalettePane);
    auto* preview = new Preview(file, images, mapBody);
    preview->setObjectName("dataPreview");
    preview->setMinimumSize(240, 180);
    mapBody->addWidget(preview);
    auto* layerTools = new QWidget(mapBody);
    auto* layerLayout = new QVBoxLayout(layerTools);
    layerLayout->setContentsMargins(0, 0, 0, 0);
    layerTools->setMinimumWidth(145);
    layerLayout->addWidget(new QLabel(QObject::tr("Layers"), layerTools));
    auto* layerPicker = new QTreeWidget(layerTools);
    layerPicker->setObjectName("tilemapActiveLayer");
    layerPicker->setAccessibleName(QObject::tr("Tile layers"));
    layerPicker->setRootIsDecorated(false);
    layerPicker->setAlternatingRowColors(true);
    layerPicker->setHeaderLabels({QObject::tr("Layer"), QObject::tr("Visibility")});
    layerPicker->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    layerPicker->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    layerPicker->header()->setStretchLastSection(false);
    layerPicker->setColumnWidth(1, 36);
    layerPicker->setHeaderHidden(true);
    layerLayout->addWidget(layerPicker, 1);
    auto* objectToggle = new QCheckBox(QObject::tr("Show room objects"), layerTools);
    objectToggle->setChecked(true);
    layerLayout->addWidget(objectToggle);
    auto* roomItems = new QListWidget(layerTools);
    roomItems->setObjectName("tilemapRoomObjects");
    roomItems->setAccessibleName(QObject::tr("Room objects"));
    roomItems->setToolTip(QObject::tr("Double-click an object to edit it."));
    layerLayout->addWidget(roomItems, 1);
    mapBody->addWidget(layerTools);
    mapBody->setStretchFactor(1, 1);
    mapBody->setSizes({185, 680, 190});
    mapBody->handle(1)->setToolTip(QObject::tr("Drag to resize the tile palette"));
    mapBody->handle(2)->setToolTip(QObject::tr("Drag to resize the layers and room objects"));
    mapLayout->addWidget(mapBody, 1);
    auto* mapHint = new QLabel(QObject::tr("Wheel zooms · Middle-drag pans · Middle-click picks a tile · Right mouse erases"), mapPage);
    mapHint->setWordWrap(true);
    mapLayout->addWidget(mapHint);
    QObject::connect(mapZoom, &QSpinBox::valueChanged, preview, &Preview::setMapZoom);
    fitMap->setObjectName("tilemapFit");
    QObject::connect(fitMap, &QPushButton::clicked, preview, &Preview::fitMap);
    preview->zoomChanged = [mapZoom](int percent) {
        const QSignalBlocker guard(mapZoom);
        mapZoom->setValue(percent);
    };
    visual->addWidget(atlasEditor);
    visual->addWidget(clipEditor);
    visual->addWidget(mapPage);
    tabs->addTab(visual, QObject::tr("Preview"));
    const auto brush = [tilePalette] {
        return tilePalette->currentItem() ? tilePalette->currentItem()->data(Qt::UserRole).toString() : QString{};
    };
    const auto filterTiles = [tilePalette](const QString& query) {
        filterFramePalette(*tilePalette, query);
        if (!tilePalette->currentItem())
            for (int row = 0; row < tilePalette->count(); ++row)
                if (auto* item = tilePalette->item(row); !item->isHidden()) {
                    tilePalette->setCurrentItem(item);
                    break;
                }
    };
    QObject::connect(tileSearch, &QLineEdit::textChanged, tilePalette, filterTiles);
    QObject::connect(tileTool, &QButtonGroup::idToggled, preview, [preview, mapHint, objectToggle](int index, bool checked) {
        if (!checked)
            return;
        preview->tool = Preview::Tool(index);
        if (preview->tool == Preview::Tool::RoomObjects && objectToggle->isEnabled())
            objectToggle->setChecked(true);
        mapHint->setText(preview->tool == Preview::Tool::RoomObjects ?
            QObject::tr("Click an object’s name or marker to edit it · Click an empty cell to place one · Shift-click to add another") :
            QObject::tr("Wheel zooms · Middle-drag pans · Middle-click picks a tile · Right mouse erases"));
    });
    QObject::connect(objectToggle, &QCheckBox::toggled, preview, [preview](bool enabled) {
        preview->showObjects = enabled;
        preview->update();
    });
    QObject::connect(tilePalette, &QListWidget::itemClicked, tileTool, [tileTool] {
        tileTool->button(int(Preview::Tool::Paint))->setChecked(true);
    });
    split->addWidget(side);
    split->addWidget(tabs);
    split->setStretchFactor(1, 1);
    split->setSizes({224, 1000});
    split->handle(1)->setToolTip(QObject::tr("Drag to resize the table list"));
    layout->addWidget(split, 1);
    auto* actions = new QHBoxLayout;
    auto* addRow = new QPushButton(icon(Icon::Add), QObject::tr("Add Row"), &dialog);
    auto* removeRow = new QPushButton(QObject::tr("Remove Row"), &dialog);
    auto* schema = new QPushButton(icon(Icon::Settings), QObject::tr("Edit Schema…"), &dialog);
    auto* validate = new QPushButton(QObject::tr("Validate"), &dialog);
    auto* undo = new QPushButton(icon(Icon::Undo), QObject::tr("Undo"), &dialog);
    auto* redo = new QPushButton(icon(Icon::Redo), QObject::tr("Redo"), &dialog);
    undo->setObjectName("dataUndo");
    redo->setObjectName("dataRedo");
    undo->setEnabled(false);
    redo->setEnabled(false);
    auto* undoKey = new QShortcut(QKeySequence::Undo, &dialog);
    auto* redoKey = new QShortcut(QKeySequence::Redo, &dialog);
    undoKey->setEnabled(false);
    redoKey->setEnabled(false);
    QObject::connect(&history, &QUndoStack::canUndoChanged, undo, &QPushButton::setEnabled);
    QObject::connect(&history, &QUndoStack::canRedoChanged, redo, &QPushButton::setEnabled);
    QObject::connect(&history, &QUndoStack::canUndoChanged, undoKey, &QShortcut::setEnabled);
    QObject::connect(&history, &QUndoStack::canRedoChanged, redoKey, &QShortcut::setEnabled);
    QObject::connect(undo, &QPushButton::clicked, &history, &QUndoStack::undo);
    QObject::connect(redo, &QPushButton::clicked, &history, &QUndoStack::redo);
    QObject::connect(undoKey, &QShortcut::activated, &history, &QUndoStack::undo);
    QObject::connect(redoKey, &QShortcut::activated, &history, &QUndoStack::redo);
    for (auto* button : {addRow, removeRow, schema, validate})
        actions->addWidget(button);
    actions->addStretch();
    actions->addWidget(undo);
    actions->addWidget(redo);
    QObject::connect(tileSettings, &QPushButton::clicked, schema, &QPushButton::click);
    layout->addLayout(actions);
    auto* status = new QLabel(&dialog);
    status->setObjectName("dataStatus");
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QString previousTable;
    QString paletteSource;
    DataRows paletteRows;
    QHash<QString, QString> currentLayer;
    QHash<QString, QSet<QString>> hiddenLayers;
    const auto activeLayer = [layerPicker] {
        return layerPicker->currentItem() ? layerPicker->currentItem()->text(0) : QString{};
    };
    QObject::connect(layerPicker, &QTreeWidget::currentItemChanged, &dialog, [&] {
        const auto current = tables->currentRow();
        if (current >= 0)
            currentLayer[file.tables[std::size_t(current)].name] = activeLayer();
    });
    QHash<QString, int> fontIds;
    const auto updateSkinSample = [&] {
        const int table = tables->currentRow(), row = patchPicker->currentIndex();
        if (table < 0 || row < 0 || file.tables[std::size_t(table)].kind != data::Kind::NinePatch)
            return;
        const auto& source = file.tables[std::size_t(table)];
        if (std::size_t(row) >= source.rows.size())
            return;
        const auto& cells = source.rows[std::size_t(row)];
        const auto get = [&](const QString& field) { return cells.value(visualColumn(source, field)); };
        const auto n = [&](const QString& field) { return get(field).toInt(); };
        const QString skin = get("skin"), part = get("part"), state = get("state");
        QFont font = patchCanvas->font();
        QColor color = patchCanvas->palette().color(QPalette::HighlightedText);
        Qt::Alignment align = Qt::AlignHCenter;
        bool wrap = part == "tooltip";
        int pad = 9;
        const auto labels = std::ranges::find(file.tables, QStringLiteral("Labels"), &data::Table::name);
        if (labels != file.tables.end()) {
            for (const auto& text : labels->rows) {
                const auto property = [&](const QString& name) { return text.value(visualColumn(*labels, name)); };
                if (property("skin") != skin || property("role") != part ||
                    (property("state") != "normal" && property("state") != state))
                    continue;
                const auto asset = property("font");
                if (!asset.isEmpty() && !fontIds.contains(asset))
                    fontIds.insert(asset, QFontDatabase::addApplicationFont(QDir(projectFolder).filePath(asset)));
                const auto families = QFontDatabase::applicationFontFamilies(fontIds.value(asset, -1));
                if (!families.isEmpty())
                    font.setFamily(families.front());
                font.setPixelSize(std::clamp(property("size").toInt(), 6, 120));
                font.setLetterSpacing(QFont::AbsoluteSpacing, property("spacing").toDouble());
                color = QColor(std::clamp(property("red").toInt(), 0, 255), std::clamp(property("green").toInt(), 0, 255),
                    std::clamp(property("blue").toInt(), 0, 255), std::clamp(property("alpha").toInt(), 0, 255));
                align = property("alignment") == "right" ? Qt::AlignRight :
                    property("alignment") == "center" ? Qt::AlignHCenter : Qt::AlignLeft;
                wrap = property("wrap") == "true";
                pad = std::clamp(property("pad").toInt(), 0, 48);
                if (property("state") == state)
                    break;
            }
        }
        const auto sample = part == "tooltip" ? QObject::tr("A tooltip grows when its description wraps onto more lines.") :
            part == "button" ? QObject::tr("Sample button") : part == "item" ? QObject::tr("Inventory row") :
            part == "textbox" ? QObject::tr("Sample text") : QString{};
        patchCanvas->setPatch(images.image(get("atlas")), QRect(n("x"), n("y"), n("width"), n("height")),
            QMargins(n("left"), n("top"), n("right"), n("bottom")), sample, font, color, align, wrap, pad);
    };
    QObject::connect(patchPicker, &QComboBox::currentIndexChanged, &dialog, updateSkinSample);
    const auto releaseFonts = qScopeGuard([&] {
        for (const auto id : fontIds)
            if (id >= 0)
                QFontDatabase::removeApplicationFont(id);
    });
    const auto refresh = [&] {
        const QSignalBlocker block(grid);
        grid->clear();
        const auto current = tables->currentRow();
        const bool selected = current >= 0;
        const auto* tablePtr = selected ? &file.tables[std::size_t(current)] : nullptr;
        const bool tilemap = selected && tablePtr->kind == data::Kind::Tilemap;
        const bool atlas = selected && tablePtr->kind == data::Kind::Atlas;
        const bool animation = selected && tablePtr->kind == data::Kind::Animation;
        const bool ninePatch = selected && tablePtr->kind == data::Kind::NinePatch;
        const bool visualFirst = tilemap || atlas || animation || ninePatch;
        auto* page = ninePatch ? patchesPage : atlas ? static_cast<QWidget*>(atlasEditor) :
            animation ? static_cast<QWidget*>(clipEditor) : mapPage;
        visual->setCurrentWidget(page);
        tabs->setTabText(tabs->indexOf(visual), tilemap ? QObject::tr("Tilemap") : atlas ? QObject::tr("Frames") :
            animation ? QObject::tr("Clips") : ninePatch ? QObject::tr("Skin Preview") : QObject::tr("Preview"));
        const int firstIndex = tabs->indexOf(visualFirst ? static_cast<QWidget*>(visual) : grid);
        if (firstIndex != 0)
            tabs->tabBar()->moveTab(firstIndex, 0);
        const auto name = tablePtr ? tablePtr->name : QString{};
        if (name != previousTable) {
            previousTable = name;
            tabs->setCurrentIndex(0);
            preview->fitMap();
        }
        const bool showVisual = tabs->currentWidget() == visual && visualFirst;
        addRow->setVisible(!showVisual);
        removeRow->setVisible(!showVisual);
        layerTools->setVisible(tilemap);
        if (tilemap) {
            const QSignalBlocker blocker(layerPicker);
            layerPicker->clear();
            QTreeWidgetItem* active = nullptr;
            for (const auto& layer : data::effectiveLayers(*tablePtr)) {
                using enum data::LayerRole;
                const auto glyph = layer.role == Collision ? Icon::Warning : layer.role == Decoration ? Icon::Panels : Icon::Grid;
                auto* row = new QTreeWidgetItem(layerPicker, {layer.name});
                row->setIcon(0, icon(glyph));
                row->setSizeHint(0, QSize(100, 32));
                row->setData(0, Qt::UserRole, int(layer.role));
                row->setToolTip(0, QObject::tr("%1 layer").arg(data::layerRoleName(layer.role)));
                auto* eye = visualButton(layerPicker, Icon::Eye, QObject::tr("Show %1").arg(layer.name), "tileLayerEye");
                eye->setProperty("layerName", layer.name);
                eye->setCheckable(true);
                eye->setChecked(!hiddenLayers.value(name).contains(layer.name));
                eye->setIcon(icon(eye->isChecked() ? Icon::Eye : Icon::EyeOff));
                layerPicker->setItemWidget(row, 1, eye);
                QObject::connect(eye, &QToolButton::toggled, &dialog, [&, name, layer, eye](bool checked) {
                    if (checked)
                        hiddenLayers[name].remove(layer.name);
                    else
                        hiddenLayers[name].insert(layer.name);
                    eye->setIcon(icon(checked ? Icon::Eye : Icon::EyeOff));
                    preview->hiddenLayers = hiddenLayers.value(name);
                    preview->update();
                });
                if (currentLayer.value(name) == layer.name)
                    active = row;
            }
            layerPicker->setCurrentItem(active ? active : layerPicker->topLevelItem(0));
            roomItems->clear();
            const auto* objects = data::roomObjects(file, *tablePtr);
            roomItems->setVisible(objects != nullptr);
            objectToggle->setVisible(objects != nullptr);
            if (objects) {
                const auto room = visualColumn(*objects, "room");
                const auto key = visualColumn(*objects, objects->key);
                const auto kind = visualColumn(*objects, "kind");
                if (room >= 0 && key >= 0)
                    for (const auto& row : objects->rows)
                        if (row.value(room) == tablePtr->projection.room) {
                            auto* item = new QListWidgetItem(icon(Icon::Flag),
                                QStringLiteral("%1 · %2").arg(row.value(key), row.value(kind)), roomItems);
                            item->setData(Qt::UserRole, row.value(key));
                        }
            }
            preview->hiddenLayers = hiddenLayers.value(name);
            objectToggle->setEnabled(objects != nullptr);
        }
        tileTools->setVisible(tilemap);
        tilePalettePane->setVisible(tilemap);
        mapHint->setVisible(tilemap);
        if (tilemap) {
            const auto* source = frameAtlas(file, *tablePtr, "tile");
            const auto key = source ? visualColumn(*source, source->key) : -1;
            const auto sourceName = key >= 0 ? source->name : QString{};
            if (sourceName != paletteSource || (key >= 0 && paletteRows != source->rows)) {
                const auto chosenTile = brush();
                tilePalette->clear();
                paletteSource = sourceName;
                paletteRows = key >= 0 ? source->rows : DataRows{};
                for (const auto& row : paletteRows) {
                    const auto name = row.value(key);
                    if (name.isEmpty())
                        continue;
                    auto* item = new QListWidgetItem(images.frame(*source, row).thumbnail(), name, tilePalette);
                    item->setData(Qt::UserRole, name);
                    item->setToolTip(name);
                    if (name == chosenTile)
                        tilePalette->setCurrentItem(item);
                }
                filterTiles(tileSearch->text());
            }
        }
        atlasEditor->showTable(atlas ? tablePtr : nullptr);
        clipEditor->showTable(animation ? tablePtr : nullptr,
            animation ? frameAtlas(file, *tablePtr, "frame") : nullptr);
        preview->showTable(!atlas && !animation ? tablePtr : nullptr);
        if (ninePatch) {
            const QSignalBlocker pickerGuard(patchPicker);
            const auto previous = patchPicker->currentText();
            patchPicker->clear();
            const auto key = visualColumn(*tablePtr, tablePtr->key);
            for (const auto& row : tablePtr->rows)
                patchPicker->addItem(row.value(key));
            if (const int index = patchPicker->findText(previous); index >= 0)
                patchPicker->setCurrentIndex(index);
            if (tablePtr->rows.empty())
                patchCanvas->setPatch({}, {}, {}, {}, {}, {}, Qt::AlignHCenter, false, 8);
            else
                updateSkinSample();
        }
        for (auto* button : {removeTable, addRow, removeRow, schema})
            button->setEnabled(selected);
        if (!selected) {
            grid->setRowCount(0);
            grid->setColumnCount(0);
            return;
        }
        const auto& table = *tablePtr;
        grid->setColumnCount(int(table.columns.size()));
        grid->setRowCount(int(table.rows.size()));
        for (std::size_t field = 0; field < table.columns.size(); ++field) {
            const auto& column = table.columns[field];
            auto* header = new QTableWidgetItem(QStringLiteral("%1 · %2").arg(column.name, column.type));
            if (column.name == table.key)
                header->setIcon(icon(Icon::Flag));
            grid->setHorizontalHeaderItem(int(field), header);
        }
        for (std::size_t row = 0; row < table.rows.size(); ++row)
            for (std::size_t col = 0; col < table.columns.size(); ++col)
                {
                    auto* item = new QTableWidgetItem(table.rows[row].value(qsizetype(col)));
                    if (table.kind == data::Kind::Strings && table.columns[col].name != table.key && item->text().isEmpty()) {
                        item->setToolTip(table.fallbackLocale.isEmpty() ? QObject::tr("Missing translation") :
                            QObject::tr("Missing translation. Uses %1.").arg(table.fallbackLocale));
                        QFont font = item->font();
                        font.setItalic(true);
                        item->setFont(font);
                    }
                    grid->setItem(int(row), int(col), item);
                }
    };
    QObject::connect(tabs, &QTabWidget::currentChanged, &dialog, [&] {
        const auto current = tables->currentRow();
        const auto type = current >= 0 ? file.tables[std::size_t(current)].kind : data::Kind::Table;
        const bool specialized = (type >= data::Kind::Atlas && type <= data::Kind::Tilemap) || type == data::Kind::NinePatch;
        const bool showRows = tabs->currentWidget() == grid || !specialized;
        addRow->setVisible(showRows);
        removeRow->setVisible(showRows);
    });
    const auto recordRows = [&](int index, DataRows rows, const QString& label, int editorIndex = -1) {
        if (index < 0 || file.tables[std::size_t(index)].rows == rows)
            return;
        history.push(new ChangeRows(file.tables[std::size_t(index)].rows, std::move(rows), label,
            [&, index, viewIndex = editorIndex < 0 ? index : editorIndex](const DataRows& values) {
                file.tables[std::size_t(index)].rows = values;
                if (tables->currentRow() != viewIndex)
                    tables->setCurrentRow(viewIndex);
                else
                    refresh();
                status->clear();
            }));
    };
    const auto changeRows = [&](DataRows rows, const QString& label) {
        recordRows(tables->currentRow(), std::move(rows), label);
    };
    patchCanvas->changed = [&](QMargins margins) {
        const int index = tables->currentRow(), row = patchPicker->currentIndex();
        if (index < 0 || row < 0)
            return;
        const auto& table = file.tables[std::size_t(index)];
        if (table.kind != data::Kind::NinePatch || std::size_t(row) >= table.rows.size())
            return;
        auto rows = table.rows;
        const std::pair<const char*, int> changes[]{{"left", margins.left()}, {"top", margins.top()},
            {"right", margins.right()}, {"bottom", margins.bottom()}};
        for (const auto& [name, value] : changes)
            if (const auto column = visualColumn(table, name); column >= 0)
                rows[std::size_t(row)][column] = QString::number(value);
        changeRows(std::move(rows), QObject::tr("Edit nine-patch margins"));
    };
    clipEditor->changeRows = changeRows;
    atlasEditor->addFrames = [&](const QString& asset, const QString& prefix, const QList<QRect>& frames) {
        if (tables->currentRow() < 0)
            return;
        const auto& table = file.tables[std::size_t(tables->currentRow())];
        const auto key = visualColumn(table, table.key), source = visualColumn(table, "asset");
        const auto x = visualColumn(table, "x"), y = visualColumn(table, "y");
        const auto width = visualColumn(table, "width"), height = visualColumn(table, "height");
        if (std::min({key, source, x, y, width, height}) < 0) {
            status->setText(QObject::tr("The atlas needs its standard asset and rectangle columns."));
            return;
        }
        auto rows = table.rows;
        QSet<QString> usedKeys;
        std::set<std::tuple<int, int, int, int>> existing;
        for (const auto& row : rows) {
            usedKeys.insert(row.value(key));
            if (row.value(source) == asset)
                existing.emplace(row.value(x).toInt(), row.value(y).toInt(), row.value(width).toInt(), row.value(height).toInt());
        }
        int next = 1;
        for (const auto& frame : frames) {
            if (!existing.emplace(frame.x(), frame.y(), frame.width(), frame.height()).second)
                continue;
            auto row = emptyRow(table);
            do {
                row[key] = QStringLiteral("%1_%2").arg(prefix).arg(next++, 2, 10, QChar('0'));
            } while (usedKeys.contains(row[key]));
            row[source] = asset;
            row[x] = QString::number(frame.x());
            row[y] = QString::number(frame.y());
            row[width] = QString::number(frame.width());
            row[height] = QString::number(frame.height());
            rows.push_back(std::move(row));
        }
        const auto added = rows.size() - table.rows.size();
        changeRows(std::move(rows), QObject::tr("Add atlas frames"));
        status->setText(added > 0 ? QObject::tr("Added %1 frames.").arg(added) :
            QObject::tr("These rectangles already have frames on this image."));
    };
    struct TileStroke {
        int table;
        DataRows before;
        QString brush;
        QString layer;
    };
    std::optional<TileStroke> stroke;
    preview->beginTiles = [&] {
        const auto current = tables->currentRow();
        if (current < 0)
            return;
        const auto& map = file.tables[std::size_t(current)];
        const auto layer = activeLayer();
        if (preview->hiddenLayers.contains(layer)) {
            status->setText(QObject::tr("Show the active layer before editing it."));
            return;
        }
        auto activeBrush = brush();
        if (activeBrush.isEmpty() && layerPicker->currentItem() && layerPicker->currentItem()->data(0, Qt::UserRole).toInt() == int(data::LayerRole::Collision)) {
            const auto* atlas = frameAtlas(file, map, "tile");
            const auto key = atlas ? visualColumn(*atlas, atlas->key) : -1;
            if (key >= 0 && !atlas->rows.empty())
                activeBrush = atlas->rows.front().value(key);
        }
        stroke.emplace(current, map.rows, activeBrush, layer);
    };
    preview->editTile = [&](qint64 x, qint64 y, bool erase) {
        if (!stroke || (!erase && stroke->brush.isEmpty()))
            return;
        auto& table = file.tables[std::size_t(stroke->table)];
        const auto key = visualColumn(table, table.key), column = visualColumn(table, "x");
        const auto line = visualColumn(table, "y"), tile = visualColumn(table, "tile");
        const auto layer = visualColumn(table, "layer");
        if (std::min({key, column, line, tile}) < 0)
            return;
        const auto existing = std::ranges::find_if(table.rows, [&](const auto& row) {
            return row[column].toLongLong() == x && row[line].toLongLong() == y &&
                (layer < 0 || row[layer] == stroke->layer);
        });
        if (existing != table.rows.end()) {
            if (erase)
                table.rows.erase(existing);
            else
                (*existing)[tile] = stroke->brush;
        } else if (!erase) {
            auto row = emptyRow(table);
            QString id = QStringLiteral("%1:%2").arg(x).arg(y);
            if (std::ranges::any_of(table.rows, [&](const auto& other) { return other[key] == id; }))
                id += ':' + QString::fromStdString(storage::newId());
            row[key] = id;
            row[column] = QString::number(x);
            row[line] = QString::number(y);
            row[tile] = stroke->brush;
            if (layer >= 0)
                row[layer] = stroke->layer;
            table.rows.push_back(std::move(row));
        }
    };
    preview->pickTile = [&](qint64 x, qint64 y) {
        if (tables->currentRow() < 0)
            return;
        const auto& table = file.tables[std::size_t(tables->currentRow())];
        const auto column = visualColumn(table, "x"), line = visualColumn(table, "y"), tile = visualColumn(table, "tile");
        if (std::min({column, line, tile}) < 0)
            return;
        const auto layer = visualColumn(table, "layer");
        const auto cell = std::ranges::find_if(table.rows, [&](const auto& row) {
            return row[column].toLongLong() == x && row[line].toLongLong() == y &&
                (layer < 0 || row[layer] == activeLayer());
        });
        if (cell == table.rows.end())
            return;
        const auto entries = tilePalette->findItems(cell->value(tile), Qt::MatchExactly);
        if (!entries.isEmpty()) {
            if (entries.front()->isHidden())
                tileSearch->clear();
            tilePalette->setCurrentItem(entries.front());
            tilePalette->scrollToItem(entries.front());
            tileTool->button(int(Preview::Tool::Paint))->setChecked(true);
        }
    };
    preview->endTiles = [&] {
        if (!stroke)
            return;
        const int target = stroke->table;
        auto& rows = file.tables[std::size_t(target)].rows;
        auto after = std::exchange(rows, std::move(stroke->before));
        stroke.reset();
        recordRows(target, std::move(after), QObject::tr("Edit tiles"));
    };
    preview->editObject = [&](qint64 x, qint64 y, bool addNew, const QString& marker) {
        const auto current = tables->currentRow();
        if (current < 0)
            return;
        const auto& map = file.tables[std::size_t(current)];
        const auto* objects = data::roomObjects(file, map);
        if (!objects) {
            status->setText(QObject::tr("Link a scene and a Room Objects table in Tilemap Settings first."));
            return;
        }
        if (auto rows = editRoomObject(dialog, *objects, map.projection.room, x, y, addNew, marker))
            recordRows(int(objects - file.tables.data()), std::move(*rows), QObject::tr("Edit room object"), current);
    };
    QObject::connect(roomItems, &QListWidget::itemActivated, &dialog, [&](QListWidgetItem* item) {
        if (preview->editObject)
            preview->editObject(0, 0, false, item->data(Qt::UserRole).toString());
    });
    QObject::connect(editLayer, &QPushButton::clicked, &dialog, [&] {
        const auto current = tables->currentRow();
        if (current >= 0 && editLayers(dialog, file.tables[std::size_t(current)])) {
            history.clear();
            refresh();
        }
    });
    for (const auto& table : file.tables)
        tables->addItem(QStringLiteral("%1 · %2").arg(table.name, dataKindLabel(table.kind)));
    QObject::connect(tables, &QListWidget::currentRowChanged, &dialog, [&](int) { refresh(); });
    tables->reorder = [&](int from, int to) {
        history.clear();
        const QSignalBlocker blocker(tables);
        moveRow(file.tables, from, to);
        auto* item = tables->takeItem(from);
        tables->insertItem(to, item);
        tables->setCurrentRow(to);
        refresh();
    };
    grid->reorder = [&](int from, int to) {
        auto rows = file.tables[std::size_t(tables->currentRow())].rows;
        moveRow(rows, from, to);
        const auto column = grid->currentColumn();
        changeRows(std::move(rows), QObject::tr("Reorder data rows"));
        grid->setCurrentCell(to, column);
    };
    QObject::connect(grid, &QTableWidget::itemChanged, &dialog, [&](QTableWidgetItem* item) {
        const auto index = std::size_t(tables->currentRow());
        auto& table = file.tables[index];
        const auto row = std::size_t(item->row());
        const int col = item->column();
        auto& before = table.rows[row][col];
        if (before == item->text())
            return;
        if (table.columns[std::size_t(col)].name == table.key && !before.isEmpty()) {
            if (auto changed = data::changeKey(file, index, row, item->text()); !changed) {
                status->setText(changed.error());
                const QSignalBlocker guard(grid);
                item->setText(before);
                return;
            }
            // Renaming a key can also change references in other tables.
            history.clear();
            const QSignalBlocker guard(grid);
            for (int r = 0; r < grid->rowCount(); ++r)
                for (int c = 0; c < grid->columnCount(); ++c)
                    grid->item(r, c)->setText(table.rows[std::size_t(r)][c]);
        } else {
            history.clear();
            before = item->text();
        }
        status->clear();
        atlasEditor->showTable(table.kind == data::Kind::Atlas ? &table : nullptr);
        clipEditor->showTable(table.kind == data::Kind::Animation ? &table : nullptr, frameAtlas(file, table, "frame"));
        preview->update();
    });
    QObject::connect(addTable, &QPushButton::clicked, &dialog, [&] {
        StudioDialog add(&dialog);
        add.setObjectName("addDataTableDialog");
        const auto title = QObject::tr("Add Data Table");
        add.setWindowTitle(title);
        auto* stack = new QVBoxLayout(&add);
        stack->setContentsMargins(1, 1, 1, 1);
        stack->setSpacing(0);

        auto* form = new QVBoxLayout;
        form->setContentsMargins(18, 16, 18, 17);
        form->setSpacing(7);
        auto* name = new QLineEdit(&add);
        name->setObjectName("dataTableName");
        auto* kind = new QComboBox(&add);
        kind->setObjectName("dataTableKind");
        kind->setIconSize(QSize(19, 19));
        kind->setMaxVisibleItems(12);
        const std::array visuals{
            std::pair{Icon::Panels, QT_TR_NOOP("Store typed rows and look them up by key.")},
            std::pair{Icon::Settings, QT_TR_NOOP("Define reusable sets of typed settings.")},
            std::pair{Icon::Number, QT_TR_NOOP("Choose a row using its relative weight.")},
            std::pair{Icon::Line, QT_TR_NOOP("Sample values along an interpolated curve.")},
            std::pair{Icon::Grid, QT_TR_NOOP("Look up rows by their grid coordinates.")},
            std::pair{Icon::Globe, QT_TR_NOOP("Store text for multiple languages.")},
            std::pair{Icon::Move, QT_TR_NOOP("Connect rows with references for dialogue or quests.")},
            std::pair{Icon::Rectangle, QT_TR_NOOP("Slice images into named sprite frames.")},
            std::pair{Icon::Run, QT_TR_NOOP("Arrange atlas frames into animation clips.")},
            std::pair{Icon::Grid, QT_TR_NOOP("Paint tiles on ground, decoration, and collision layers.")},
            std::pair{Icon::Flag, QT_TR_NOOP("Place doors, spawn points, pickups, and zones.")},
            std::pair{Icon::Select, QT_TR_NOOP("Define scalable borders for textured controls.")}};
        static_assert(visuals.size() == std::size_t(data::Kind::NinePatch) + 1);
        for (int i = 0; i < int(visuals.size()); ++i)
            kind->addItem(icon(visuals[i].first), dataKindLabel(data::Kind(i)));
        const auto field = [&](const QString& text, QWidget* control) {
            auto* label = new QLabel(text, &add);
            label->setObjectName("addTableFieldLabel");
            label->setBuddy(control);
            control->setAccessibleName(text);
            form->addWidget(label);
            form->addWidget(control);
        };
        field(QObject::tr("Table name"), name);
        form->addSpacing(6);
        field(QObject::tr("Table type"), kind);
        auto* hint = new QLabel(&add);
        hint->setWordWrap(true);
        hint->setObjectName("addTableTypeHint");
        hint->setMinimumHeight(hint->fontMetrics().lineSpacing() * 2);
        form->addWidget(hint);
        const auto showHint = [hint, &visuals](int index) {
            hint->setText(index < 0 ? QString{} : QObject::tr(visuals[index].second));
        };
        QObject::connect(kind, &QComboBox::currentIndexChanged, &add, showHint);
        showHint(kind->currentIndex());
        stack->addLayout(form, 1);

        auto* footer = new QWidget(&add);
        footer->setObjectName("studioDialogFooter");
        auto* actions = new QHBoxLayout(footer);
        actions->setContentsMargins(18, 11, 18, 11);
        actions->addStretch();
        auto* cancel = new QPushButton(QObject::tr("Cancel"), footer);
        auto* create = new QPushButton(QObject::tr("Add Table"), footer);
        create->setObjectName("confirmAddDataTable");
        create->setDefault(true);
        styleDialogActions({cancel, create}, create);
        actions->addWidget(cancel);
        actions->addWidget(create);
        stack->addWidget(footer);
        QObject::connect(cancel, &QPushButton::clicked, &add, &QDialog::reject);
        QObject::connect(create, &QPushButton::clicked, &add, &QDialog::accept);
        const auto updateCreate = [name, create] { create->setEnabled(!name->text().trimmed().isEmpty()); };
        QObject::connect(name, &QLineEdit::textChanged, &add, updateCreate);
        updateCreate();
        name->setFocus();
        add.resize(QSize(486, 270).boundedTo(add.screen()->availableGeometry().size() * 0.9));
        if (add.exec() != QDialog::Accepted)
            return;
        auto created = tableTemplate(name->text().trimmed(), data::Kind(kind->currentIndex()));
        if (created.kind == data::Kind::Animation || created.kind == data::Kind::Tilemap) {
            const auto atlas = std::ranges::find(file.tables, data::Kind::Atlas, &data::Table::kind);
            if (atlas != file.tables.end())
                created.columns.back().type = '@' + atlas->name;
        }
        history.clear();
        file.tables.push_back(std::move(created));
        const auto& table = file.tables.back();
        tables->addItem(QStringLiteral("%1 · %2").arg(table.name, dataKindLabel(table.kind)));
        tables->setCurrentRow(tables->count() - 1);
    });
    QObject::connect(removeTable, &QPushButton::clicked, &dialog, [&] {
        const int row = tables->currentRow();
        history.clear();
        file.tables.erase(file.tables.begin() + row);
        delete tables->takeItem(row);
        refresh();
    });
    QObject::connect(addRow, &QPushButton::clicked, &dialog, [&] {
        const auto& table = file.tables[std::size_t(tables->currentRow())];
        auto rows = table.rows;
        rows.push_back(emptyRow(table));
        changeRows(std::move(rows), QObject::tr("Add data row"));
        tabs->setCurrentWidget(grid);
        grid->setCurrentCell(grid->rowCount() - 1, 0);
    });
    QObject::connect(removeRow, &QPushButton::clicked, &dialog, [&] {
        if (const int row = grid->currentRow(); row >= 0) {
            auto rows = file.tables[std::size_t(tables->currentRow())].rows;
            rows.erase(rows.begin() + row);
            changeRows(std::move(rows), QObject::tr("Remove data row"));
        }
    });
    QObject::connect(schema, &QPushButton::clicked, &dialog, [&] {
        if (editSchema(dialog, file.tables[std::size_t(tables->currentRow())], file, scenes)) {
            history.clear();
            refresh();
        }
    });
    const auto jump = [&](const QString& table, int row) {
        const auto found = std::ranges::find(file.tables, table, &data::Table::name);
        if (found == file.tables.end())
            return;
        tables->setCurrentRow(int(found - file.tables.begin()));
        if (row >= 0 && row < grid->rowCount()) {
            tabs->setCurrentWidget(grid);
            grid->setCurrentCell(row, 0);
        }
    };
    const auto check = [&] {
        const auto compiled = data::compile(file, projectFolder);
        const auto rooms = compiled ? data::validateRooms(file, scenes) : std::unexpected(compiled.error());
        if (rooms) {
            status->setText(QObject::tr("All tables are valid."));
            return true;
        }
        const auto problem = dataProblemLocation(rooms.error());
        jump(problem.first, problem.second);
        status->setText(rooms.error());
        return false;
    };
    QObject::connect(validate, &QPushButton::clicked, &dialog, [&] { check(); });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!check())
            return;
        if (const auto result = data::write(filePath, file); !result) {
            status->setText(result.error());
            return;
        }
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (!file.tables.empty())
        tables->setCurrentRow(0);
    refresh();
    if (!initialTable.isEmpty())
        jump(initialTable, initialRow);
    if (create)
        status->setText(QObject::tr("Add columns and rows, then save the .data file."));
    const auto maximum = (dialog.screen()->availableGeometry().size() - QSize(36, 60)).expandedTo(QSize(300, 260));
    const auto preferred = settings.value("dataEditor/size", QSize(1380, 870)).toSize();
    dialog.resize(preferred.boundedTo(maximum));
    split->restoreState(settings.value("dataEditor/workspace").toByteArray());
    mapBody->restoreState(settings.value("dataEditor/tilemap").toByteArray());
    // Older saved layouts include a wider handle. Keep their pane sizes and use the Studio grip.
    split->setHandleWidth(-1);
    mapBody->setHandleWidth(-1);
    const bool saved = dialog.exec() == QDialog::Accepted;
    settings.setValue("dataEditor/size", dialog.normalGeometry().isValid() ? dialog.normalGeometry().size() : dialog.size());
    settings.setValue("dataEditor/workspace", split->saveState());
    settings.setValue("dataEditor/tilemap", mapBody->saveState());
    return saved;
}

} // namespace flow::studio
