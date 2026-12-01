#include "studio/uidesigner.h"
#include "studio/dialog.h"

#include "document/storage.h"
#include "studio/visualdata.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QDrag>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTreeWidget>
#include <QUndoStack>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QCheckBox>
#include <QInputDialog>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace flow::studio {
namespace {

constexpr auto widgetMime = "application/x-flowlang-ui-widget";
constexpr auto nodeMime = "application/x-flowlang-ui-node";

ui::Node* findNode(ui::Node& root, const QString& id)
{
    if (root.id == id)
        return &root;
    for (auto& child : root.children)
        if (auto* match = findNode(child, id))
            return match;
    return nullptr;
}

std::optional<ui::Node> extract(ui::Node& root, const QString& id)
{
    const auto match = std::ranges::find(root.children, id, &ui::Node::id);
    if (match != root.children.end()) {
        auto node = std::move(*match);
        root.children.erase(match);
        return node;
    }
    for (auto& child : root.children)
        if (auto result = extract(child, id))
            return result;
    return {};
}

ui::Node* parentNode(ui::Node& root, const QString& id)
{
    if (std::ranges::find(root.children, id, &ui::Node::id) != root.children.end())
        return &root;
    for (auto& child : root.children)
        if (auto* parent = parentNode(child, id))
            return parent;
    return nullptr;
}

QJsonObject sampleInputs(const ui::Template& layout, int index = 0)
{
    QJsonObject values;
    for (const auto& input : layout.inputs) {
        auto value = input.previewValue;
        if (value.isUndefined())
            value = input.defaultValue;
        if (value.isUndefined()) {
            if (input.type == "string")
                value = QStringLiteral("%1 %2").arg(input.name).arg(index + 1);
            else if (input.type == "bool")
                value = true;
            else
                value = index + 1;
        }
        values.insert(input.name, value);
    }
    return values;
}

ui::Node previewNode(const ui::File& file, const ui::Node& node, const QJsonObject& inputs,
                     int& remaining, const QString& prefix = {}, int depth = 0, bool allowSamples = true)
{
    if (depth >= 32 || remaining <= 0)
        return ui::widget("Label", prefix + node.id);
    --remaining;
    const auto component = [&](const QString& name) {
        return std::ranges::find(file.templates, name, &ui::Template::name);
    };
    const auto id = prefix + node.id;
    if (node.kind == "Component") {
        const auto model = component(node.component);
        if (model != file.templates.end() && model->component) {
            auto values = sampleInputs(*model);
            for (auto arg = node.arguments.begin(); arg != node.arguments.end(); ++arg)
                values[arg.key()] = arg->isObject() ? inputs.value(arg->toObject()["input"].toString()) : arg.value();
            auto expanded = previewNode(file, model->root, values, remaining, id + '-', depth + 1, allowSamples);
            expanded.id = id;
            return expanded;
        }
    }
    auto result = node;
    result.id = id;
    result.caption = ui::previewText(node.caption, inputs);
    result.tooltip = ui::previewText(node.tooltip, inputs);
    if (!node.enabledFrom.isEmpty()) result.enabled = inputs.value(node.enabledFrom).toBool(node.enabled);
    if (!node.styleFrom.isEmpty()) result.style = inputs.value(node.styleFrom).toString(node.style);
    result.children.clear();
    for (const auto& child : node.children) {
        if (remaining <= 0) break;
        result.children.push_back(previewNode(file, child, inputs, remaining, prefix, depth + 1, allowSamples));
    }
    const auto sample = component(node.previewComponent);
    if (allowSamples && !node.previewComponent.isEmpty() && sample != file.templates.end() && sample->component)
        for (int i = 0; i < node.previewCount && remaining > 0; ++i) {
            auto values = sampleInputs(*sample, i);
            if (values.contains("available")) values["available"] = i != 1;
            if (values.contains("quantity")) values["quantity"] = i == 1 ? 0 : i + 1;
            if (i != 0 && values.contains("itemName"))
                values["itemName"] = i == 1 ? QStringLiteral("Out of stock") : QStringLiteral("Sample item %1").arg(i + 1);
            result.children.push_back(previewNode(file, sample->root, values, remaining,
                id + QStringLiteral("-sample-%1-").arg(i), depth + 1, false));
        }
    return result;
}

class Palette final : public QListWidget {
public:
    using QListWidget::QListWidget;
protected:
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override
    {
        auto* data = new QMimeData;
        if (!items.empty()) data->setData(widgetMime, items.front()->text().toUtf8());
        return data;
    }
};

class Tree final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;
    std::function<bool(const QString&, const QString&, const QString&, int)> dropped;
protected:
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override
    {
        auto* data = new QMimeData;
        if (!items.empty()) data->setData(nodeMime, items.front()->data(0, Qt::UserRole).toString().toUtf8());
        return data;
    }
    QStringList mimeTypes() const override { return {widgetMime, nodeMime}; }
    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasFormat(widgetMime) || event->mimeData()->hasFormat(nodeMime))
            event->acceptProposedAction();
    }
    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->mimeData()->hasFormat(widgetMime) || event->mimeData()->hasFormat(nodeMime))
            event->acceptProposedAction();
    }
    void dropEvent(QDropEvent* event) override
    {
        const auto point = event->position().toPoint();
        auto* item = itemAt(point);
        int placement = 0;
        if (item) {
            const auto row = visualItemRect(item);
            if (point.y() < row.top() + row.height() / 4) placement = -1;
            else if (point.y() > row.bottom() - row.height() / 4) placement = 1;
        }
        if (dropped && dropped(QString::fromUtf8(event->mimeData()->data(widgetMime)),
            QString::fromUtf8(event->mimeData()->data(nodeMime)), item ? item->data(0, Qt::UserRole).toString() : QString{}, placement))
            event->acceptProposedAction();
    }
};

struct PreviewBox {
    ui::Node node;
    QRectF bounds;
    QRectF clip;
};

QSizeF natural(const ui::Node& node)
{
    double width = 0, height = 0, maxWidth = 0, maxHeight = 0;
    for (const auto& child : node.children) {
        const auto size = natural(child);
        width += size.width();
        height += size.height();
        maxWidth = std::max(maxWidth, size.width());
        maxHeight = std::max(maxHeight, size.height());
    }
    const double gaps = node.gap * std::max(0, int(node.children.size()) - 1);
    if (node.kind == "HBox" || node.kind == "Item") {
        width += gaps;
        height = maxHeight;
    } else if (node.kind == "Grid") {
        const auto columns = std::clamp(node.columns, 1, 32);
        const auto rows = (int(node.children.size()) + columns - 1) / columns;
        width = maxWidth * columns + node.gap * (columns - 1);
        height = maxHeight * rows + node.gap * std::max(0, rows - 1);
    } else {
        width = maxWidth;
        height += gaps;
    }
    return {node.width > 0 ? node.width : width + 2 * node.padding,
        node.height > 0 ? node.height : height + 2 * node.padding};
}

void arrange(const ui::Node& node, const QRectF& bounds, const QRectF& clip, qreal scroll, std::vector<PreviewBox>& boxes)
{
    boxes.push_back({node, bounds, clip});
    if (node.children.empty()) return;
    const bool horizontal = node.kind == "HBox" || node.kind == "Item";
    const bool grid = node.kind == "Grid";
    const bool scrolling = node.kind == "Scroll";
    const qreal padding = node.kind == "Item" ? 8 : node.padding;
    const qreal width = std::max(0.0, bounds.width() - 2 * padding - (scrolling ? 14.0 : 0.0));
    qreal fixedWidth = 0, fixedHeight = 0, maxHeight = 0;
    int flexible = 0;
    for (const auto& child : node.children) {
        const auto hint = natural(child);
        fixedWidth += hint.width();
        fixedHeight += hint.height();
        maxHeight = std::max(maxHeight, hint.height());
        flexible += hint.width() == 0;
    }
    const double gaps = node.gap * std::max(0, int(node.children.size()) - 1);
    const qreal cell = std::max(0.0, (width - fixedWidth - gaps) / std::max(1, flexible));
    const auto columns = std::clamp(node.columns, 1, 32);
    const qreal gridWidth = std::max(0.0, (width - node.gap * (columns - 1)) / columns);
    qreal x = bounds.x() + padding, y = bounds.y() + padding - (scrolling ? scroll : 0);
    int column = 0;
    const auto bodyClip = clip.intersected(bounds);
    for (const auto& child : node.children) {
        const auto hint = natural(child);
        qreal w = width, h = hint.height(), cx = x, cy = y;
        if (horizontal) {
            w = hint.width() == 0 ? cell : std::min(hint.width(), std::max(0.0, bounds.right() - padding - x));
            cy += std::max(0.0, (bounds.height() - 2 * padding - h) / 2);
        } else if (grid) {
            w = gridWidth;
            h = maxHeight;
        } else {
            if (child.kind == "Scroll" || child.kind == "VBox")
                h = std::min(h, std::max(0.0, bounds.height() - 2 * padding - (fixedHeight - h) - gaps));
            if (child.alignment != "stretch" && child.width > 0) {
                w = std::min(w, child.width);
                if (child.alignment == "center") cx += (width - w) / 2;
                else if (child.alignment == "right") cx += width - w;
            }
        }
        arrange(child, {cx, cy, w, h}, bodyClip, scroll, boxes);
        if (horizontal || (grid && ++column < columns)) x += w + node.gap;
        else { column = 0; x = bounds.x() + padding; y += h + node.gap; }
    }
}

struct PaintStyle {
    QString atlas;
    QRect source;
    QMargins slices;
    QColor foreground;
    qreal fontSize = 0;
    QString fontFamily;
    bool wrap = false;
    Qt::Alignment align = Qt::AlignLeft;
};

QString role(const QString& kind)
{
    if (kind == "Icon") return "item-icon";
    if (kind == "Textbox") return "textbox";
    if (kind == "Checkbox" || kind == "Slider") return "control-frame";
    return kind.toLower();
}

bool interactive(const ui::Node& node)
{
    return node.enabled && QStringList{"Button", "Item", "Slider", "Checkbox", "Textbox"}.contains(node.kind);
}

class Canvas final : public QWidget {
public:
    Canvas(VisualImages& images, const QString& folder, const std::vector<data::File>& sources, QWidget* parent)
        : QWidget(parent), images_(images)
    {
        setObjectName("uiDesignerCanvas");
        setMinimumSize(300, 260);
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setAcceptDrops(true);
        for (const auto& data : sources)
            for (const auto& table : data.tables) {
                for (const auto& row : table.rows) {
                    const auto get = [&](const QString& name) { return row.value(visualColumn(table, name)); };
                    const QString skin = get("skin"), state = get("state");
                    if (skin.isEmpty() || state.isEmpty()) continue;
                    if (!skins.contains(skin)) skins.append(skin);
                    const auto key = [&](const QString& part) { return skin + '/' + part + '/' + state; };
                    if (table.kind == data::Kind::NinePatch && !get("part").isEmpty()) {
                        auto& style = styles_[key(get("part"))];
                        style.atlas = get("atlas");
                        style.source = {get("x").toInt(), get("y").toInt(), get("width").toInt(), get("height").toInt()};
                        style.slices = {get("left").toInt(), get("top").toInt(), get("right").toInt(), get("bottom").toInt()};
                    }
                    if (!get("role").isEmpty() && !get("font").isEmpty()) {
                        auto& style = styles_[key(get("role"))];
                        style.foreground = QColor(get("red").toInt(), get("green").toInt(), get("blue").toInt(), get("alpha").toInt());
                        style.fontSize = get("size").toDouble();
                        const auto font = get("font");
                        const auto candidate = QFileInfo(QDir(folder).filePath(font)).canonicalFilePath();
                        const auto root = QFileInfo(folder).canonicalFilePath() + '/';
                        if (candidate.startsWith(root) && !fontIds_.contains(candidate))
                            fontIds_[candidate] = QFontDatabase::addApplicationFont(candidate);
                        const auto families = QFontDatabase::applicationFontFamilies(fontIds_.value(candidate, -1));
                        if (!families.isEmpty())
                            style.fontFamily = families.front();
                        style.wrap = get("wrap") == "true";
                        style.align = get("alignment") == "right" ? Qt::AlignRight :
                            get("alignment") == "center" ? Qt::AlignHCenter : Qt::AlignLeft;
                    }
                }
            }
        skins.sort();
    }

    ~Canvas() override
    {
        for (const auto id : fontIds_)
            if (id >= 0)
                QFontDatabase::removeApplicationFont(id);
    }

    QStringList skins;
    QString skin;
    QString selected;
    QSize viewport{640, 400};
    bool showGrid = false;
    bool rehearse = false;
    std::function<void(const QString&)> selectedNode;
    std::function<void(const QString&)> activated;
    std::function<bool(const QString&, const QString&, const QString&, int)> dropped;

    void setRoot(ui::Node root)
    {
        root_ = std::move(root);
        update();
    }

    void setRehearsal(bool enabled)
    {
        rehearse = enabled;
        focus_.clear();
        if (enabled) setFocus();
        update();
    }

protected:
    bool event(QEvent* event) override
    {
        if (rehearse && event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
                keyPressEvent(key);
                return true;
            }
        }
        return QWidget::event(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), palette().brush(QPalette::Base));
        scale_ = std::max(0.03, std::min(qreal(width() - 24) / viewport.width(), qreal(height() - 24) / viewport.height()));
        origin_ = QPointF((width() - viewport.width() * scale_) / 2, (height() - viewport.height() * scale_) / 2);
        painter.translate(origin_);
        painter.scale(scale_, scale_);
        const QRectF frame{QPointF(), QSizeF(viewport)};
        painter.setClipRect(frame);
        painter.fillRect(frame, palette().brush(QPalette::Window));
        if (showGrid) {
            painter.setPen(QPen(palette().color(QPalette::Mid), 0));
            for (int x = 0; x < viewport.width(); x += 16) painter.drawLine(x, 0, x, viewport.height());
            for (int y = 0; y < viewport.height(); y += 16) painter.drawLine(0, y, viewport.width(), y);
        }
        if (root_.id.isEmpty()) return;
        const auto size = natural(root_).boundedTo(QSizeF(std::max(1, viewport.width() - 28), std::max(1, viewport.height() - 24)));
        boxes_.clear();
        arrange(root_, {(viewport.width()-size.width())/2, (viewport.height()-size.height())/2, size.width(), size.height()},
            frame, scroll_, boxes_);
        if (rehearse && focus_.isEmpty())
            if (auto start = std::ranges::find_if(boxes_, [](const PreviewBox& box) { return interactive(box.node); }); start != boxes_.end())
                focus_ = start->node.id;
        for (const auto& box : boxes_) draw(painter, box);
        if (rehearse) {
            const auto tip = std::ranges::find_if(boxes_, [&](const PreviewBox& box) { return box.node.id == focus_; });
            if (tip != boxes_.end() && !tip->node.tooltip.isEmpty()) {
                auto bounds = QRectF(tip->bounds.x(), tip->bounds.bottom() + 6, std::min(270, viewport.width() - 16), 54);
                if (bounds.bottom() > frame.bottom() - 6) bounds.moveBottom(tip->bounds.top() - 6);
                bounds.moveLeft(std::clamp(bounds.left(), 6.0, std::max(6.0, frame.right() - bounds.width() - 6)));
                bounds.moveTop(std::max(6.0, bounds.y()));
                const auto* style = lookup("tooltip", "normal");
                if (!patch(painter, bounds, style)) painter.fillRect(bounds, palette().brush(QPalette::ToolTipBase));
                caption(painter, bounds, tip->node.tooltip, style, Qt::AlignLeft | Qt::AlignVCenter, true);
            }
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton) return;
        const auto hit = at(event->position(), false);
        if (!hit) return;
        if (rehearse) {
            for (auto it = boxes_.rbegin(); it != boxes_.rend(); ++it) {
                const auto point = (event->position()-origin_) / scale_;
                if (interactive(it->node) && it->bounds.contains(point) && it->clip.contains(point)) {
                    focus_ = it->node.id;
                    if (activated) activated(focus_);
                    update();
                    break;
                }
            }
        } else if (selectedNode) selectedNode(hit->node.id);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (!rehearse) { QWidget::keyPressEvent(event); return; }
        if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Space) && activated && !focus_.isEmpty()) {
            activated(focus_);
            return;
        }
        const int key = event->key();
        if (key != Qt::Key_Down && key != Qt::Key_Up && key != Qt::Key_Tab && key != Qt::Key_Backtab) {
            QWidget::keyPressEvent(event);
            return;
        }
        std::vector<const PreviewBox*> options;
        for (const auto& box : boxes_) if (interactive(box.node)) options.push_back(&box);
        if (options.empty()) return;
        const auto current = std::ranges::find_if(options, [&](const PreviewBox* box) { return box->node.id == focus_; });
        const int direction = key == Qt::Key_Up || key == Qt::Key_Backtab ? -1 : 1;
        const auto index = (current - options.begin() + direction + qsizetype(options.size())) % qsizetype(options.size());
        const auto& box = *options[index];
        focus_ = box.node.id;
        if (box.bounds.bottom() > box.clip.bottom()) scroll_ += box.bounds.bottom() - box.clip.bottom();
        if (box.bounds.top() < box.clip.top()) scroll_ += box.bounds.top() - box.clip.top();
        scroll_ = std::max(0.0, scroll_);
        update();
    }

    void wheelEvent(QWheelEvent* event) override
    {
        double limit = 0;
        for (const auto& box : boxes_)
            if (box.node.kind == "Scroll")
                for (const auto& item : boxes_)
                    if (item.clip.intersects(box.bounds) && item.bounds.height() > 0)
                        limit = std::max(limit, item.bounds.bottom() + scroll_ - box.bounds.bottom());
        scroll_ = std::clamp(scroll_ - event->angleDelta().y() / 4.0, 0.0, limit);
        update();
        event->accept();
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (!rehearse && (event->mimeData()->hasFormat(widgetMime) || event->mimeData()->hasFormat(nodeMime)))
            event->acceptProposedAction();
    }

    void dropEvent(QDropEvent* event) override
    {
        const auto* target = at(event->position(), true);
        if (target && dropped && dropped(QString::fromUtf8(event->mimeData()->data(widgetMime)),
            QString::fromUtf8(event->mimeData()->data(nodeMime)), target->node.id, 0))
            event->acceptProposedAction();
    }

private:
    const PreviewBox* at(const QPointF& position, bool containers) const
    {
        const auto point = (position - origin_) / scale_;
        for (auto it = boxes_.rbegin(); it != boxes_.rend(); ++it)
            if ((!containers || ui::container(it->node.kind)) && it->bounds.contains(point) && it->clip.contains(point))
                return &*it;
        return nullptr;
    }

    const PaintStyle* lookup(const QString& part, const QString& state) const
    {
        const auto key = skin + '/' + part + '/';
        const auto exact = styles_.constFind(key + state);
        const auto fallback = styles_.constFind(key + "normal");
        return exact != styles_.cend() ? &*exact : fallback != styles_.cend() ? &*fallback : nullptr;
    }

    bool patch(QPainter& painter, QRectF dest, const PaintStyle* style)
    {
        if (!style || style->atlas.isEmpty() || style->source.isEmpty()) return false;
        const auto image = images_.image(style->atlas);
        if (image.isNull()) return false;
        const auto cuts = [](qreal at, qreal length, int first, int last) -> std::array<qreal, 4> {
            const auto ratio = std::min(1.0, length / std::max(1, first + last));
            return {at, at + first * ratio, at + length - last * ratio, at + length};
        };
        const auto s = style->source;
        const auto m = style->slices;
        const auto sx = cuts(s.x(), s.width(), m.left(), m.right()), sy = cuts(s.y(), s.height(), m.top(), m.bottom());
        const auto dx = cuts(dest.x(), dest.width(), m.left(), m.right()), dy = cuts(dest.y(), dest.height(), m.top(), m.bottom());
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 3; ++x)
                painter.drawImage(QRectF(QPointF(dx[x],dy[y]), QPointF(dx[x+1],dy[y+1])), image,
                    QRectF(QPointF(sx[x],sy[y]), QPointF(sx[x+1],sy[y+1])));
        return true;
    }

    void caption(QPainter& painter, const QRectF& bounds, const QString& text, const PaintStyle* style,
                 Qt::Alignment alignment, bool wrapping = false)
    {
        auto font = this->font();
        if (style && !style->fontFamily.isEmpty()) font.setFamily(style->fontFamily);
        if (style && style->fontSize > 0) font.setPixelSize(std::clamp(qRound(style->fontSize), 5, 128));
        else font.setPixelSize(14);
        painter.setFont(font);
        painter.setPen(style && style->foreground.isValid() ? style->foreground : palette().color(QPalette::Text));
        if (style && style->fontSize > 0) alignment = style->align | Qt::AlignVCenter;
        painter.drawText(bounds.adjusted(5, 2, -5, -2),
            int(alignment) | ((wrapping || (style && style->wrap)) ? Qt::TextWordWrap : Qt::TextSingleLine), text);
    }

    void draw(QPainter& painter, const PreviewBox& box)
    {
        auto bounds = box.bounds.intersected(box.clip);
        if (bounds.isEmpty()) return;
        painter.save();
        painter.setClipRect(box.clip, Qt::IntersectClip);
        const auto& node = box.node;
        const auto state = !node.enabled ? QStringLiteral("disabled") : rehearse && node.id == focus_ ? QStringLiteral("focus") : QStringLiteral("normal");
        const auto defaultPart = role(node.kind);
        const auto* style = lookup(node.style.isEmpty() ? defaultPart : node.style, state);
        if (!style) style = lookup(defaultPart, state);
        const bool painted = patch(painter, box.bounds, style);
        if (!painted && (node.kind == "Panel" || node.kind == "Scroll" || interactive(node) || node.kind == "Item")) {
            painter.fillRect(box.bounds, palette().brush(node.kind == "Panel" ? QPalette::AlternateBase : QPalette::Button));
            painter.setPen(QPen(palette().color(QPalette::Mid), 1));
            painter.drawRect(box.bounds);
        }
        if (node.kind == "Slider") {
            auto track = QRectF(box.bounds.x() + box.bounds.width() * 0.52, box.bounds.center().y() - 3,
                box.bounds.width() * 0.42, 6);
            patch(painter, track, lookup("slider-track", state));
            patch(painter, QRectF(track.topLeft(), QSizeF(track.width() * 0.6, track.height())), lookup("slider-fill", state));
            patch(painter, {track.x() + track.width() * 0.6 - 5, track.y() - 5, 10, 16}, lookup("slider-thumb", state));
            bounds.setWidth(bounds.width() * 0.5);
        } else if (node.kind == "Checkbox") {
            patch(painter, {bounds.x() + 6, bounds.center().y() - 10, 20, 20}, lookup("checkbox-box", state));
            patch(painter, {bounds.x() + 8, bounds.center().y() - 8, 16, 16}, lookup("checkmark", state));
            bounds.adjust(30, 0, 0, 0);
        }
        if (!node.caption.isEmpty())
            caption(painter, bounds, node.caption, style, node.kind == "Heading" || node.kind == "Button" ? Qt::AlignCenter : Qt::AlignLeft | Qt::AlignVCenter);
        if ((!rehearse && node.id == selected) || (rehearse && node.id == focus_)) {
            painter.setPen(QPen(palette().color(QPalette::Highlight), 2, Qt::DashLine));
            painter.drawRect(box.bounds.adjusted(1, 1, -1, -1));
        }
        painter.restore();
    }

    VisualImages& images_;
    ui::Node root_;
    QHash<QString, PaintStyle> styles_;
    QHash<QString, int> fontIds_;
    std::vector<PreviewBox> boxes_;
    QPointF origin_;
    qreal scale_ = 1;
    qreal scroll_ = 0;
    QString focus_;
};

class Edit final : public QUndoCommand {
public:
    Edit(QString title, ui::File before, ui::File after, std::function<void(const ui::File&)> apply)
        : QUndoCommand(title), before_(std::move(before)), after_(std::move(after)), apply_(std::move(apply)) {}
    void undo() override { apply_(before_); }
    void redo() override { apply_(after_); }
private:
    ui::File before_, after_;
    std::function<void(const ui::File&)> apply_;
};

QJsonValue readValue(const QString& text)
{
    if (text.trimmed().isEmpty()) return QJsonValue(QJsonValue::Undefined);
    const auto parsed = QJsonDocument::fromJson(("[" + text + "]").toUtf8()).array();
    return parsed.size() == 1 ? parsed.at(0) : QJsonValue(QJsonValue::Undefined);
}

QString writeValue(const QJsonValue& value)
{
    if (value.isUndefined()) return {};
    const auto bytes = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(bytes.sliced(1, bytes.size()-2));
}

} // namespace

bool editUiLayout(QWidget* parent, const QString& path, const QString& folder, ui::File file,
                  const std::vector<data::File>& skins, const QString& selectedTemplate)
{
    StudioDialog dialog(parent);
    dialog.setObjectName("uiDesigner");
    dialog.setWindowTitle(QObject::tr("UI Designer · %1").arg(file.module));
    dialog.setWindowFlag(Qt::WindowMaximizeButtonHint);
    dialog.resize(1200, 720);
    QSettings settings;
    QUndoStack undo;
    undo.setUndoLimit(60);
    QSet<QString> styles;
    for (const auto& skin : skins) styles.unite(ui::skinStyles(skin));
    VisualImages images(folder);
    auto* root = new QVBoxLayout(&dialog);
    auto* bar = new QHBoxLayout;
    root->addLayout(bar);
    auto* templates = new QComboBox(&dialog);
    templates->setObjectName("uiTemplates");
    auto* newLayout = new QPushButton(QObject::tr("New Layout"), &dialog);
    auto* newComponent = new QPushButton(QObject::tr("New Component"), &dialog);
    auto* inputs = new QPushButton(QObject::tr("Inputs…"), &dialog);
    auto* historyBack = new QPushButton(QObject::tr("Undo"), &dialog);
    auto* historyNext = new QPushButton(QObject::tr("Redo"), &dialog);
    historyBack->setEnabled(false);
    historyNext->setEnabled(false);
    bar->addWidget(templates, 1);
    for (auto* button : {newLayout, newComponent, inputs, historyBack, historyNext}) bar->addWidget(button);

    auto* split = visualSplitter("uiDesignerWorkspaceSplit", &dialog);
    split->setChildrenCollapsible(true);
    root->addWidget(split, 1);
    auto* side = new QWidget(split);
    auto* sideLayout = new QVBoxLayout(side);
    auto* tree = new Tree(side);
    tree->setObjectName("uiWidgetTree");
    tree->setHeaderLabels({QObject::tr("Widget"), QObject::tr("Kind")});
    tree->setDragDropMode(QAbstractItemView::DragDrop);
    tree->setDefaultDropAction(Qt::CopyAction);
    tree->setDragEnabled(true);
    tree->setAcceptDrops(true);
    tree->setDropIndicatorShown(true);
    auto* palette = new Palette(side);
    palette->setObjectName("uiWidgetPalette");
    palette->addItems(ui::widgetKinds());
    palette->setDragEnabled(true);
    palette->setDragDropMode(QAbstractItemView::DragOnly);
    auto* remove = new QPushButton(QObject::tr("Remove Widget"), side);
    remove->setEnabled(false);
    sideLayout->addWidget(tree, 3);
    sideLayout->addWidget(new QLabel(QObject::tr("Widgets"), side));
    sideLayout->addWidget(palette, 2);
    sideLayout->addWidget(remove);

    auto* center = new QWidget(split);
    auto* centerLayout = new QVBoxLayout(center);
    auto* previewBar = new QHBoxLayout;
    centerLayout->addLayout(previewBar);
    auto* canvas = new Canvas(images, folder, skins, center);
    auto* localeChoice = new QComboBox(center);
    localeChoice->setObjectName("uiPreviewLocale");
    localeChoice->addItem(QObject::tr("Preview defaults"), QString{});
    QStringList locales;
    for (const auto& asset : skins)
        for (const auto& table : asset.tables)
            locales.append(data::translationLocales(table));
    locales.removeDuplicates();
    locales.sort();
    for (const auto& locale : locales)
        localeChoice->addItem(locale, locale);
    localeChoice->setVisible(!locales.isEmpty());
    auto* skinChoice = new QComboBox(center);
    skinChoice->setObjectName("uiPreviewSkin");
    skinChoice->addItem(QObject::tr("Studio colors"), QString{});
    for (const auto& skin : canvas->skins)
        skinChoice->addItem(skin, skin);
    const bool rememberSkin = settings.value("uiDesigner/rememberSkin", true).toBool();
    const auto storedSkin = rememberSkin ? settings.value("uiDesigner/skin").toString() : QString{};
    skinChoice->setCurrentIndex(std::max(0, skinChoice->findData(storedSkin)));
    auto* width = new QSpinBox(center);
    auto* height = new QSpinBox(center);
    width->setObjectName("uiPreviewWidth");
    height->setObjectName("uiPreviewHeight");
    width->setRange(160, 2560);
    height->setRange(120, 2000);
    width->setValue(settings.value("uiDesigner/width", 640).toInt());
    height->setValue(settings.value("uiDesigner/height", 400).toInt());
    auto* grid = new QCheckBox(QObject::tr("Grid"), center);
    grid->setChecked(settings.value("uiDesigner/grid", false).toBool());
    auto* rehearsal = new QCheckBox(QObject::tr("Try Navigation"), center);
    rehearsal->setObjectName("uiTryNavigation");
    for (auto* control : std::initializer_list<QWidget*>{skinChoice, localeChoice, width, new QLabel("×", center), height, grid, rehearsal})
        previewBar->addWidget(control);
    centerLayout->addWidget(canvas, 1);

    auto* scroll = new QScrollArea(split);
    scroll->setWidgetResizable(true);
    auto* inspector = new QWidget(scroll);
    auto* form = new QFormLayout(inspector);
    scroll->setWidget(inspector);
    auto* id = new QLineEdit(inspector);
    id->setObjectName("uiWidgetId");
    auto* kindChoice = new QComboBox(inspector);
    kindChoice->setObjectName("uiWidgetKind");
    kindChoice->addItems(ui::widgetKinds());
    auto* caption = new QLineEdit(inspector);
    caption->setObjectName("uiWidgetCaption");
    auto* tooltip = new QLineEdit(inspector);
    auto* style = new QComboBox(inspector);
    style->setEditable(true);
    QStringList styleNames(styles.begin(), styles.end());
    styleNames.sort();
    style->addItem({});
    style->addItems(styleNames);
    auto* enabled = new QCheckBox(inspector);
    auto* enabledFrom = new QLineEdit(inspector);
    auto* styleFrom = new QLineEdit(inspector);
    auto* align = new QComboBox(inspector);
    align->addItems({"stretch", "left", "center", "right"});
    auto* w = new QDoubleSpinBox(inspector);
    auto* h = new QDoubleSpinBox(inspector);
    auto* pad = new QDoubleSpinBox(inspector);
    auto* gap = new QDoubleSpinBox(inspector);
    for (auto* field : {w,h,pad,gap}) field->setRange(0,8192);
    auto* columns = new QSpinBox(inspector);
    columns->setRange(1,32);
    auto* component = new QComboBox(inspector);
    auto* arguments = new QLineEdit(inspector);
    arguments->setPlaceholderText(QStringLiteral("{}"));
    auto* editArguments = new QPushButton(QObject::tr("Edit Arguments…"), inspector);
    editArguments->setObjectName("editUiArguments");
    auto* sample = new QComboBox(inspector);
    auto* sampleCount = new QSpinBox(inspector);
    sampleCount->setRange(0,20);
    form->addRow(QObject::tr("Widget ID"),id);
    form->addRow(QObject::tr("Kind"),kindChoice);
    form->addRow(QObject::tr("Caption"),caption);
    form->addRow(QObject::tr("Tooltip"),tooltip);
    form->addRow(QObject::tr("Style"),style);
    form->addRow(QObject::tr("Style input"),styleFrom);
    form->addRow(QObject::tr("Enabled"),enabled);
    form->addRow(QObject::tr("Enabled input"),enabledFrom);
    form->addRow(QObject::tr("Alignment"),align);
    form->addRow(QObject::tr("Width"),w);
    form->addRow(QObject::tr("Height"),h);
    form->addRow(QObject::tr("Padding"),pad);
    form->addRow(QObject::tr("Gap"),gap);
    form->addRow(QObject::tr("Grid columns"),columns);
    form->addRow(QObject::tr("Component"),component);
    form->addRow(editArguments);
    form->addRow(QObject::tr("Arguments (JSON)"),arguments);
    form->addRow(QObject::tr("Sample component"),sample);
    form->addRow(QObject::tr("Sample rows"),sampleCount);
    split->setSizes({244, 680, 280});

    auto* status = new QLabel(&dialog);
    status->setObjectName("uiDesignerStatus");
    status->setWordWrap(true);
    root->addWidget(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);

    int active = 0;
    QString selected;
    bool populating = false;
    const auto showCanvas = [&] {
        if (active < 0 || std::size_t(active) >= file.templates.size()) return;
        const auto& current = file.templates[active];
        auto values = sampleInputs(current);
        const auto locale = localeChoice->currentData().toString();
        if (!locale.isEmpty())
            for (const auto& input : current.inputs) {
                const auto parts = input.previewTranslation.split('.');
                if (parts.size() < 3)
                    continue;
                const auto asset = std::ranges::find(skins, parts[0], &data::File::name);
                if (asset == skins.end())
                    continue;
                const auto table = std::ranges::find(asset->tables, parts[1], &data::Table::name);
                if (table == asset->tables.end() || table->kind != data::Kind::Strings)
                    continue;
                const auto translated = data::translatedText(*table, parts.mid(2).join('.'), locale);
                if (!translated.isEmpty())
                    values[input.name] = translated;
            }
        if (values.contains("skinLabel") && !skinChoice->currentData().toString().isEmpty()) {
            auto name = skinChoice->currentData().toString();
            name[0] = name[0].toUpper();
            values["skinLabel"] = name;
        }
        canvas->skin = skinChoice->currentData().toString();
        canvas->viewport = {width->value(), height->value()};
        canvas->showGrid = grid->isChecked();
        canvas->selected = selected;
        int remaining = 2000;
        canvas->setRoot(previewNode(file, current.root, values, remaining));
    };
    const auto loadProperties = [&] {
        const bool previous = std::exchange(populating, true);
        const auto* node = file.templates.empty() ? nullptr : findNode(file.templates[active].root, selected);
        inspector->setEnabled(node != nullptr);
        remove->setEnabled(false);
        if (node) {
            id->setText(node->id); kindChoice->setCurrentText(node->kind);
            caption->setText(node->caption); tooltip->setText(node->tooltip);
            style->setCurrentText(node->style); styleFrom->setText(node->styleFrom); enabledFrom->setText(node->enabledFrom);
            enabled->setChecked(node->enabled); align->setCurrentText(node->alignment);
            w->setValue(node->width); h->setValue(node->height); pad->setValue(node->padding); gap->setValue(node->gap);
            columns->setValue(node->columns); sampleCount->setValue(node->previewCount);
            component->clear(); sample->clear(); sample->addItem({});
            for (const auto& option : file.templates)
                if (option.component) { component->addItem(option.name); sample->addItem(option.name); }
            component->setCurrentIndex(component->findText(node->component));
            sample->setCurrentText(node->previewComponent);
            arguments->setText(QString::fromUtf8(QJsonDocument(node->arguments).toJson(QJsonDocument::Compact)));
            for (auto* field : std::initializer_list<QWidget*>{component, editArguments, arguments}) form->setRowVisible(field, node->kind == "Component");
            for (auto* field : std::initializer_list<QWidget*>{pad, gap, sample}) form->setRowVisible(field, ui::container(node->kind));
            form->setRowVisible(sampleCount, ui::container(node->kind) && !node->previewComponent.isEmpty());
            form->setRowVisible(columns, node->kind == "Grid");
            remove->setEnabled(node->id != file.templates[active].root.id);
        }
        populating = previous;
        showCanvas();
    };
    const auto refresh = [&] {
        const QSignalBlocker templateSignals(templates);
        const QSignalBlocker treeSignals(tree);
        templates->clear();
        for (const auto& layout : file.templates)
            templates->addItem(layout.component ? QObject::tr("%1 · Component").arg(layout.name) : layout.name);
        active = std::clamp(active, 0, std::max(0, int(file.templates.size()) - 1));
        templates->setCurrentIndex(active);
        tree->clear();
        if (!file.templates.empty()) {
            auto& widget = file.templates[active].root;
            if (!findNode(widget, selected)) selected = widget.id;
            const auto add = [&](const auto& self, const ui::Node& node, QTreeWidgetItem* parentItem) -> void {
                auto* row = parentItem ? new QTreeWidgetItem(parentItem, {node.id, node.kind}) :
                    new QTreeWidgetItem(tree, {node.id, node.kind});
                row->setData(0, Qt::UserRole, node.id);
                if (node.id == selected) tree->setCurrentItem(row);
                for (const auto& child : node.children) self(self, child, row);
            };
            add(add, widget, nullptr);
            tree->expandAll();
        }
        loadProperties();
    };
    const auto apply = [&](const ui::File& fileValue) {
        file = fileValue;
        refresh();
    };
    const auto edit = [&](ui::File next, const QString& title) {
        undo.push(new Edit(title, file, std::move(next), apply));
        status->clear();
    };
    QObject::connect(historyBack, &QPushButton::clicked, &undo, &QUndoStack::undo);
    QObject::connect(historyNext, &QPushButton::clicked, &undo, &QUndoStack::redo);
    QObject::connect(&undo, &QUndoStack::canUndoChanged, historyBack, &QPushButton::setEnabled);
    QObject::connect(&undo, &QUndoStack::canRedoChanged, historyNext, &QPushButton::setEnabled);
    QObject::connect(templates, &QComboBox::currentIndexChanged, &dialog, [&](int table) {
        if (table < 0) return;
        active = table; selected.clear();
        refresh();
    });
    QObject::connect(tree, &QTreeWidget::currentItemChanged, &dialog, [&](QTreeWidgetItem* item) {
        if (item) { selected = item->data(0, Qt::UserRole).toString(); loadProperties(); }
    });
    canvas->selectedNode = [&](const QString& name) {
        for (QTreeWidgetItemIterator it(tree); *it; ++it)
            if ((*it)->data(0, Qt::UserRole).toString() == name) { tree->setCurrentItem(*it); break; }
    };
    canvas->activated = [&](const QString& name) { status->setText(QObject::tr("Activated %1").arg(name)); };
    const auto drop = [&](const QString& kind, const QString& source, const QString& requested, int side) {
        if (file.templates.empty()) return false;
        auto next = file;
        auto& model = next.templates[active].root;
        const auto targetName = requested.isEmpty() ? model.id : requested;
        if (source == model.id || source == targetName) return false;
        std::optional<ui::Node> moved;
        if (!source.isEmpty()) moved = extract(model, source);
        else if (ui::widgetKinds().contains(kind)) {
            QString name = kind.toLower();
            for (int suffix = 2; findNode(model, name); ++suffix)
                name = kind.toLower() + QString::number(suffix);
            moved = ui::widget(kind, name);
            if (kind == "Component")
                if (const auto definition = std::ranges::find_if(file.templates, [&](const ui::Template& value) {
                    return value.component && value.name != file.templates[active].name;
                }); definition != file.templates.end())
                    moved->component = definition->name;
            if (kind == "Button" || kind == "Label" || kind == "Heading" || kind == "Slider" || kind == "Checkbox")
                moved->caption = kind;
        }
        if (!moved) return false;
        auto* target = findNode(model, targetName);
        if (!target) return false;
        const auto droppedName = moved->id;
        if (side == 0 && ui::container(target->kind)) target->children.push_back(std::move(*moved));
        else if (auto* parentNodeValue = parentNode(model, targetName)) {
            auto row = std::ranges::find(parentNodeValue->children, targetName, &ui::Node::id);
            if (side >= 0) ++row;
            parentNodeValue->children.insert(row, std::move(*moved));
        } else return false;
        selected = droppedName;
        edit(std::move(next), source.isEmpty() ? QObject::tr("Add widget") : QObject::tr("Move widget"));
        return true;
    };
    tree->dropped = drop; canvas->dropped = drop;
    QObject::connect(palette, &QListWidget::itemDoubleClicked, &dialog, [&](auto* item) { drop(item->text(), {}, selected, 0); });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (file.templates.empty())
            return;
        auto next = file;
        if (extract(next.templates[active].root, selected)) edit(std::move(next), QObject::tr("Remove widget"));
    });
    const auto commit = [&] -> bool {
        if (populating || file.templates.empty()) return true;
        auto next = file;
        auto& rootNode = next.templates[active].root;
        auto* node = findNode(rootNode, selected);
        if (!node) return true;
        const auto name = id->text().trimmed();
        const auto desiredKind = kindChoice->currentText();
        if (!node->children.empty() && !ui::container(desiredKind)) {
            status->setText(QObject::tr("Move the child widgets before changing this container into a control."));
            return false;
        }
        if (name != selected && findNode(rootNode, name)) {
            status->setText(QObject::tr("Widget IDs must be unique."));
            return false;
        }
        QJsonObject args = node->arguments;
        if (node->kind == "Component") {
            QJsonParseError error;
            auto parsed = QJsonDocument::fromJson(arguments->text().toUtf8(), &error);
            if (!parsed.isObject()) {
                status->setText(QObject::tr("Enter a JSON object for component arguments."));
                return false;
            }
            args = parsed.object();
        }
        const auto nextComponent = node->kind == "Component" ? component->currentText() : node->component;
        if (name == node->id && desiredKind == node->kind && caption->text() == node->caption && tooltip->text() == node->tooltip &&
            style->currentText() == node->style && enabledFrom->text() == node->enabledFrom && styleFrom->text() == node->styleFrom &&
            enabled->isChecked() == node->enabled && align->currentText() == node->alignment &&
            w->value() == node->width && h->value() == node->height && pad->value() == node->padding &&
            gap->value() == node->gap && columns->value() == node->columns && nextComponent == node->component &&
            sample->currentText() == node->previewComponent && sampleCount->value() == node->previewCount && args == node->arguments)
            return true;
        const auto previousDefaults = ui::widget(node->kind, {});
        const auto nextDefaults = ui::widget(desiredKind, {});
        node->kind = desiredKind;
        node->id = name; node->caption = caption->text(); node->tooltip = tooltip->text();
        node->style = style->currentText(); node->enabled = enabled->isChecked();
        node->enabledFrom = enabledFrom->text(); node->styleFrom = styleFrom->text(); node->alignment = align->currentText();
        node->width = w->value(); node->height = h->value(); node->padding = pad->value(); node->gap = gap->value();
        node->columns = columns->value(); node->component = nextComponent; node->arguments = args;
        node->previewComponent = sample->currentText(); node->previewCount = sampleCount->value();
        if (!ui::container(desiredKind)) node->previewComponent.clear();
        if (desiredKind != "Component") { node->component.clear(); node->arguments = {}; }
        if (node->width == previousDefaults.width) node->width = nextDefaults.width;
        if (node->height == previousDefaults.height) node->height = nextDefaults.height;
        if (node->padding == previousDefaults.padding) node->padding = nextDefaults.padding;
        if (node->gap == previousDefaults.gap) node->gap = nextDefaults.gap;
        if (node->columns == previousDefaults.columns) node->columns = nextDefaults.columns;
        selected = name;
        edit(std::move(next), QObject::tr("Edit widget properties"));
        return true;
    };
    for (auto* field : {id, caption, tooltip, enabledFrom, styleFrom, arguments, style->lineEdit()})
        QObject::connect(field, &QLineEdit::editingFinished, &dialog, commit);
    for (auto* field : {w,h,pad,gap}) QObject::connect(field, &QDoubleSpinBox::editingFinished, &dialog, commit);
    for (auto* field : {columns,sampleCount}) QObject::connect(field, &QSpinBox::editingFinished, &dialog, commit);
    for (auto* field : {kindChoice, align, style, component, sample}) QObject::connect(field, &QComboBox::activated, &dialog, commit);
    QObject::connect(enabled, &QCheckBox::clicked, &dialog, commit);
    QObject::connect(editArguments, &QPushButton::clicked, &dialog, [&] {
        const auto reference = std::ranges::find(file.templates, component->currentText(), &ui::Template::name);
        if (reference == file.templates.end())
            return;
        StudioDialog editor(&dialog);
        editor.setWindowTitle(QObject::tr("%1 Arguments").arg(reference->name));
        auto* fields = new QFormLayout(&editor);
        struct Argument {
            const ui::Input* input;
            QComboBox* mode;
            QLineEdit* literal;
        };
        std::vector<Argument> rows;
        const auto current = QJsonDocument::fromJson(arguments->text().toUtf8()).object();
        for (const auto& input : reference->inputs) {
            auto* line = new QWidget(&editor);
            auto* layout = new QHBoxLayout(line);
            layout->setContentsMargins(0,0,0,0);
            auto* mode = new QComboBox(line);
            mode->addItem(QObject::tr("Value"), QStringLiteral("value"));
            if (!input.defaultValue.isUndefined())
                mode->addItem(QObject::tr("Default"), QStringLiteral("default"));
            for (const auto& field : file.templates[active].inputs)
                if (field.type == input.type)
                    mode->addItem(QObject::tr("Use %1").arg(field.name), QStringLiteral("bind:") + field.name);
            auto* raw = new QLineEdit(line);
            const auto value = current.value(input.name);
            if (value.isObject())
                mode->setCurrentIndex(std::max(0, mode->findData("bind:" + value.toObject()["input"].toString())));
            else if (value.isUndefined() && !input.defaultValue.isUndefined())
                mode->setCurrentIndex(mode->findData("default"));
            else
                raw->setText(input.type == "string" ? value.toString() : writeValue(value));
            raw->setEnabled(mode->currentData() == "value");
            QObject::connect(mode, &QComboBox::currentIndexChanged, raw, [mode, raw] { raw->setEnabled(mode->currentData() == "value"); });
            layout->addWidget(mode);
            layout->addWidget(raw, 1);
            fields->addRow(QStringLiteral("%1 (%2)").arg(input.name,input.type), line);
            rows.push_back({&input, mode, raw});
        }
        auto* error = new QLabel(&editor);
        fields->addRow(error);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,&editor);
        fields->addRow(buttons);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &editor, &QDialog::reject);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &editor, [&] {
            QJsonObject values;
            for (const auto& row : rows) {
                const auto mode = row.mode->currentData().toString();
                if (mode == "default") continue;
                if (mode.startsWith("bind:")) {
                    values[row.input->name] = QJsonObject{{"input",mode.mid(5)}};
                    continue;
                }
                const auto value = row.input->type == "string" ? QJsonValue(row.literal->text()) : readValue(row.literal->text());
                if ((row.input->type == "bool" && !value.isBool()) ||
                    ((row.input->type == "f64" || row.input->type == "i64") && !value.isDouble()) ||
                    (row.input->type == "i64" && std::trunc(value.toDouble()) != value.toDouble())) {
                    error->setText(QObject::tr("Enter a %1 value for %2.").arg(row.input->type,row.input->name));
                    return;
                }
                values[row.input->name] = value;
            }
            arguments->setText(QString::fromUtf8(QJsonDocument(values).toJson(QJsonDocument::Compact)));
            editor.accept();
        });
        editor.resize(490, editor.sizeHint().height());
        if (editor.exec() == QDialog::Accepted)
            commit();
    });
    const auto makeTemplate = [&](bool isComponent) {
        const auto name = QInputDialog::getText(&dialog, isComponent ? QObject::tr("New Component") :
            QObject::tr("New Layout"), QObject::tr("Name")).trimmed();
        if (name.isEmpty() || std::ranges::find(file.templates, name, &ui::Template::name) != file.templates.end())
            return;
        auto next = file;
        next.templates.push_back({name, isComponent, {}, ui::example(file.id, file.module).templates.front().root});
        active = int(next.templates.size()) - 1;
        selected.clear();
        edit(std::move(next), QObject::tr("Add template"));
    };
    QObject::connect(newLayout, &QPushButton::clicked, &dialog, [&] { makeTemplate(false); });
    QObject::connect(newComponent, &QPushButton::clicked, &dialog, [&] { makeTemplate(true); });
    QObject::connect(inputs, &QPushButton::clicked, &dialog, [&] {
        if (file.templates.empty()) return;
        StudioDialog editor(&dialog);
        editor.setWindowTitle(QObject::tr("Template Inputs"));
        auto* outer = new QVBoxLayout(&editor);
        auto* table = new QTableWidget(0,5,&editor);
        table->setHorizontalHeaderLabels({QObject::tr("Name"),QObject::tr("Type"),QObject::tr("Default (JSON)"),QObject::tr("Preview (JSON)"),QObject::tr("Preview translation (Module.Table.key)")});
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        outer->addWidget(table);
        const auto addLine = [&](const ui::Input& input) {
            const int row = table->rowCount(); table->insertRow(row);
            const QString columns[]{input.name,input.type,writeValue(input.defaultValue),writeValue(input.previewValue),input.previewTranslation};
            for (int i = 0; i < 5; ++i) table->setItem(row,i,new QTableWidgetItem(columns[i]));
        };
        for (const auto& input : file.templates[active].inputs) addLine(input);
        auto* controls = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,&editor);
        auto* add = controls->addButton(QObject::tr("Add Input"), QDialogButtonBox::ActionRole);
        auto* deleteInput = controls->addButton(QObject::tr("Remove Input"), QDialogButtonBox::ActionRole);
        outer->addWidget(controls);
        QObject::connect(add, &QPushButton::clicked, &editor, [&] { addLine({"name","string"}); });
        QObject::connect(deleteInput, &QPushButton::clicked, &editor, [&] { if (table->currentRow() >= 0) table->removeRow(table->currentRow()); });
        QObject::connect(controls, &QDialogButtonBox::accepted, &editor, &QDialog::accept);
        QObject::connect(controls, &QDialogButtonBox::rejected, &editor, &QDialog::reject);
        editor.resize(780,325);
        if (editor.exec() != QDialog::Accepted) return;
        auto next = file;
        auto& fields = next.templates[active].inputs;
        fields.clear();
        for (int row = 0; row < table->rowCount(); ++row) {
            const auto def = table->item(row,2)->text(), sampleValue = table->item(row,3)->text();
            auto defaultValue = readValue(def), previewValue = readValue(sampleValue);
            if ((!def.trimmed().isEmpty() && defaultValue.isUndefined()) || (!sampleValue.trimmed().isEmpty() && previewValue.isUndefined())) {
                status->setText(QObject::tr("Enter valid JSON literals for input defaults and previews."));
                return;
            }
            fields.push_back({table->item(row,0)->text(),table->item(row,1)->text(),defaultValue,previewValue,table->item(row,4)->text().trimmed()});
        }
        edit(std::move(next), QObject::tr("Edit template inputs"));
    });
    QObject::connect(skinChoice, &QComboBox::currentIndexChanged, &dialog, showCanvas);
    QObject::connect(localeChoice, &QComboBox::currentIndexChanged, &dialog, showCanvas);
    QObject::connect(width, &QSpinBox::valueChanged, &dialog, showCanvas);
    QObject::connect(height, &QSpinBox::valueChanged, &dialog, showCanvas);
    QObject::connect(grid, &QCheckBox::toggled, &dialog, showCanvas);
    QObject::connect(rehearsal, &QCheckBox::toggled, canvas, &Canvas::setRehearsal);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!commit())
            return;
        if (const auto compiled = ui::compile(file, styles); !compiled) { status->setText(compiled.error()); return; }
        if (const auto result = ui::write(path, file); !result) { status->setText(result.error()); return; }
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto requested = std::ranges::find(file.templates, selectedTemplate, &ui::Template::name);
    if (requested != file.templates.end()) active = int(requested - file.templates.begin());
    refresh();
    const bool saved = dialog.exec() == QDialog::Accepted;
    if (rememberSkin)
        settings.setValue("uiDesigner/skin", skinChoice->currentData());
    return saved;
}

} // namespace flow::studio
