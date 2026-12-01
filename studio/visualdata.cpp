#include "studio/visualdata.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDataStream>
#include <QDoubleSpinBox>
#include <QDrag>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QImageReader>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QIODevice>
#include <QListWidget>
#include <QMimeData>
#include <QSlider>
#include <QSplitter>
#include <QTimer>
#include <QToolButton>
#include <QUuid>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <optional>

namespace flow::studio {

QToolButton* visualButton(QWidget* parent, Icon glyph, const QString& label, const char* name)
{
    auto* button = new QToolButton(parent);
    if (name)
        button->setObjectName(name);
    button->setIcon(icon(glyph));
    button->setIconSize({18, 18});
    button->setText(label);
    button->setToolTip(label);
    button->setAccessibleName(label);
    button->setMinimumSize(30, 28);
    return button;
}

qsizetype visualColumn(const data::Table& table, const QString& name)
{
    const auto field = std::ranges::find(table.columns, name, &data::Column::name);
    return field == table.columns.end() ? -1 : field - table.columns.begin();
}

const data::Table* frameAtlas(const data::File& file, const data::Table& table, const QString& field)
{
    const auto index = visualColumn(table, field);
    if (index < 0 || !table.columns[index].type.startsWith('@'))
        return nullptr;
    const auto atlas = std::ranges::find(file.tables, table.columns[index].type.mid(1), &data::Table::name);
    return atlas == file.tables.end() || atlas->kind != data::Kind::Atlas ? nullptr : &*atlas;
}

QSplitter* visualSplitter(const char* name, QWidget* parent)
{
    auto* split = new QSplitter(Qt::Horizontal, parent);
    split->setObjectName(QString::fromLatin1(name));
    split->setChildrenCollapsible(false);
    return split;
}

namespace {

class ThumbnailDelegate final : public QStyledItemDelegate {
public:
    explicit ThumbnailDelegate(QListWidget& list) : QStyledItemDelegate(&list), list_(list) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override
    {
        return list_.gridSize() - QSize(4, 4);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QStyleOptionViewItem panel(option);
        initStyleOption(&panel, index);
        const auto icon = panel.icon;
        const auto lines = index.data(Qt::DisplayRole).toString().split('\n');
        panel.showDecorationSelected = true;
        panel.icon = {};
        panel.text.clear();
        list_.style()->drawControl(QStyle::CE_ItemViewItem, &panel, painter, &list_);

        const auto area = option.rect.adjusted(4, 4, -4, -4);
        const auto iconSize = list_.iconSize().boundedTo(area.size());
        const QRect iconRect(QPoint(area.center().x() - iconSize.width() / 2, area.top()), iconSize);
        icon.paint(painter, iconRect, Qt::AlignCenter,
            option.state.testFlag(QStyle::State_Enabled) ? QIcon::Normal : QIcon::Disabled);

        painter->save();
        painter->setFont(option.font);
        painter->setPen(option.palette.color(option.state.testFlag(QStyle::State_Selected) ?
            QPalette::HighlightedText : QPalette::Text));
        int y = iconRect.bottom() + 3;
        for (const auto& line : lines) {
            const QRect textRect(area.left(), y, area.width(), option.fontMetrics.height());
            if (textRect.bottom() > area.bottom())
                break;
            painter->drawText(textRect, Qt::AlignCenter | Qt::TextSingleLine,
                option.fontMetrics.elidedText(line, Qt::ElideRight, textRect.width()));
            y += textRect.height();
        }
        painter->restore();
    }

private:
    const QListWidget& list_;
};

} // namespace

void configureThumbnails(QListWidget& list, QSize icon, int width, int textLines)
{
    list.setIconSize(icon);
    list.setGridSize({width, icon.height() + list.fontMetrics().height() * textLines + 18});
    list.setItemDelegate(new ThumbnailDelegate(list));
}

QLineEdit* frameSearch(const char* name, QWidget* parent)
{
    auto* search = new QLineEdit(parent);
    search->setObjectName(QString::fromLatin1(name));
    search->setAccessibleName(QWidget::tr("Filter frames by name"));
    search->setPlaceholderText(QWidget::tr("Filter frames…"));
    search->setClearButtonEnabled(true);
    return search;
}

void filterFramePalette(QListWidget& palette, const QString& query)
{
    const auto filter = query.trimmed();
    for (int row = 0; row < palette.count(); ++row) {
        auto* frame = palette.item(row);
        const bool match = frame->data(Qt::UserRole).toString().contains(filter, Qt::CaseInsensitive);
        frame->setHidden(!match);
        if (!match) {
            frame->setSelected(false);
            if (frame == palette.currentItem())
                palette.setCurrentItem(nullptr, QItemSelectionModel::NoUpdate);
        }
    }
}

int canvasWheelZoom(int percent, const QWheelEvent& event)
{
    const int angle = event.angleDelta().y();
    const double steps = angle ? angle / 120.0 : event.pixelDelta().y() / 60.0;
    if (steps == 0)
        return percent;
    const auto factor = std::pow(1.2, std::clamp(steps, -24.0, 24.0));
    const int target = qRound(percent * factor);
    return std::clamp(target == percent ? target + (steps > 0 ? 1 : -1) : target, 10, 800);
}

QPointF zoomedPan(QPointF pan, QPointF center, QPointF anchor, int from, int to)
{
    return anchor - center - (anchor - center - pan) * (double(to) / from);
}

QIcon VisualFrame::thumbnail() const
{
    if (!source.isValid() || !image.rect().contains(source))
        return {};
    return QIcon(QPixmap::fromImage(image.copy(source).scaled(48, 48, Qt::KeepAspectRatio, Qt::FastTransformation)));
}

VisualImages::VisualImages(QString folder) : folder_(std::move(folder)) {}

QString VisualImages::path(const QString& asset) const
{
    if (asset.isEmpty())
        return {};
    const auto clean = QDir::cleanPath(asset);
    if (QDir::isAbsolutePath(clean) || clean == ".." || clean.startsWith("../"))
        return {};
    return QDir(folder_).filePath(clean);
}

bool VisualImages::canRead(const QString& asset) const
{
    const auto file = path(asset);
    return !file.isEmpty() && QImageReader(file).canRead();
}

QImage VisualImages::image(const QString& asset)
{
    const auto file = path(asset);
    if (file.isEmpty())
        return {};
    if (!images_.contains(file))
        images_.insert(file, QImage(file));
    return images_.value(file);
}

VisualFrame VisualImages::frame(const data::Table& atlas, const QStringList& row)
{
    const auto value = [&](const QString& name) {
        const auto index = visualColumn(atlas, name);
        return index >= 0 ? row.value(index) : QString{};
    };
    return {image(value("asset")), {value("x").toInt(), value("y").toInt(),
        value("width").toInt(), value("height").toInt()}};
}

VisualFrame VisualImages::resolve(const data::Table* atlas, const QString& key)
{
    if (!atlas)
        return {};
    const auto index = visualColumn(*atlas, atlas->key);
    if (index < 0)
        return {};
    const auto row = std::ranges::find_if(atlas->rows, [&](const auto& entry) { return entry.value(index) == key; });
    return row == atlas->rows.end() ? VisualFrame{} : frame(*atlas, *row);
}

class AtlasCanvas final : public QWidget {
public:
    explicit AtlasCanvas(QWidget* parent) : QWidget(parent)
    {
        setObjectName("atlasCanvas");
        setAccessibleName(tr("Spritesheet grid"));
        setMinimumSize(220, 180);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    std::function<void()> selectionChanged;
    std::function<void(int)> zoomChanged;
    QSize cell{32, 32};
    QPoint offset;
    QSize gap{0, 0};
    bool custom = false;
    bool snapPixels = true;
    bool all = false;
    QImage image;
    QList<QRect> existing;
    QSet<QPoint> selected;
    QList<QRect> rectangles;

    void resetSelection()
    {
        all = false;
        selected.clear();
        rectangles.clear();
        changed();
    }

    void setZoom(int percent)
    {
        zoomAt(percent, rect().center());
    }

    void fit()
    {
        fitted_ = true;
        pan_ = {};
        const double size = image.isNull() ? 1.0 :
            std::min((width() - 20.0) / image.width(), (height() - 20.0) / image.height());
        zoom_ = std::clamp(qRound(size * 100), 10, 800);
        if (zoomChanged)
            zoomChanged(zoom_);
        update();
    }

    QSize count() const
    {
        const auto stride = cell + gap;
        const auto usable = image.size() - QSize(offset.x(), offset.y());
        return {usable.width() < cell.width() ? 0 : 1 + (usable.width() - cell.width()) / stride.width(),
                usable.height() < cell.height() ? 0 : 1 + (usable.height() - cell.height()) / stride.height()};
    }

    QRect cellAt(QPoint index) const
    {
        return {offset + QPoint(index.x() * (cell.width() + gap.width()), index.y() * (cell.height() + gap.height())), cell};
    }

    qint64 selectionCount() const
    {
        const auto cells = count();
        return rectangles.size() + (all ? qint64(cells.width()) * cells.height() : selected.size());
    }

    void changed()
    {
        update();
        if (selectionChanged)
            selectionChanged();
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QPainter painter(this);
        if (image.isNull()) {
            painter.drawText(rect(), Qt::AlignCenter, tr("Choose a spritesheet to start."));
            return;
        }
        painter.fillRect(event->rect(), palette().brush(QPalette::AlternateBase));
        const auto scale = zoom_ / 100.0;
        const auto origin = imageOrigin();
        painter.translate(origin);
        painter.scale(scale, scale);
        painter.drawImage(QPoint(), image);
        const auto visible = QRectF((QPointF(event->rect().topLeft()) - origin) / scale,
            QSizeF(event->rect().size()) / scale).toAlignedRect();
        const auto dims = count();
        const auto stride = cell + gap;
        if (!custom && cell.width() * scale >= 3 && cell.height() * scale >= 3) {
            QPen grid(palette().color(QPalette::Mid));
            grid.setCosmetic(true);
            painter.setPen(grid);
            const int firstX = std::max(0, (visible.left() - offset.x()) / stride.width());
            const int firstY = std::max(0, (visible.top() - offset.y()) / stride.height());
            const int endX = std::min(dims.width(), 1 + (visible.right() - offset.x()) / stride.width());
            const int endY = std::min(dims.height(), 1 + (visible.bottom() - offset.y()) / stride.height());
            auto highlight = palette().color(QPalette::Highlight);
            highlight.setAlpha(105);
            for (int y = firstY; y < endY; ++y)
                for (int x = firstX; x < endX; ++x) {
                    const auto bounds = cellAt({x, y});
                    if (all || selected.contains({x, y}) || (dragging_ && dragCells().contains({x, y})))
                        painter.fillRect(bounds, highlight);
                    painter.drawRect(bounds);
                }
        }
        if (custom && snapPixels && scale >= 6.0) {
            const auto area = visible.intersected(image.rect());
            auto color = palette().color(QPalette::Mid);
            color.setAlpha(105);
            QPen pixelGuide(color);
            pixelGuide.setCosmetic(true);
            painter.setPen(pixelGuide);
            for (int x = area.left(); !area.isEmpty() && x <= area.right() + 1; ++x)
                painter.drawLine(x, area.top(), x, area.bottom() + 1);
            for (int y = area.top(); !area.isEmpty() && y <= area.bottom() + 1; ++y)
                painter.drawLine(area.left(), y, area.right() + 1, y);
        }
        QPen frameGuide(palette().color(QPalette::Link));
        frameGuide.setCosmetic(true);
        painter.setPen(frameGuide);
        for (const auto& frame : existing)
            if (visible.intersects(frame))
                painter.drawRect(frame);
        frameGuide.setColor(palette().color(QPalette::Highlight));
        painter.setPen(frameGuide);
        for (const auto& frame : rectangles)
            if (visible.intersects(frame))
                painter.drawRect(frame);
        if (dragging_ && custom)
            painter.drawRect(customBounds());
    }

    void wheelEvent(QWheelEvent* event) override
    {
        if (image.isNull() || dragging_ || panStart_) {
            event->ignore();
            return;
        }
        zoomAt(canvasWheelZoom(zoom_, *event), event->position());
        event->accept();
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        if (fitted_)
            fit();
    }

    void hideEvent(QHideEvent* event) override
    {
        panStart_.reset();
        dragging_ = false;
        unsetCursor();
        QWidget::hideEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (image.isNull() || dragging_ || panStart_)
            return;
        if (event->button() == Qt::MiddleButton) {
            panStart_ = event->position() - pan_;
            fitted_ = false;
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        const auto dims = count();
        const auto scale = zoom_ / 100.0;
        const auto size = QSizeF(image.size()) * scale;
        if (event->button() != Qt::LeftButton || (!custom && dims.isEmpty()) ||
            !QRectF(imageOrigin(), size).contains(event->position()))
            return;
        dragging_ = true;
        start_ = end_ = sourcePoint(event->position());
        customStart_ = customEnd_ = customPoint(event->position());
        if (!(event->modifiers() & Qt::ControlModifier))
            resetSelection();
        event->accept();
        update();
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (panStart_ && event->buttons().testFlag(Qt::MiddleButton)) {
            pan_ = event->position() - *panStart_;
            update();
            return;
        }
        if (!dragging_)
            return;
        end_ = sourcePoint(event->position());
        customEnd_ = customPoint(event->position());
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (panStart_ && event->button() == Qt::MiddleButton) {
            pan_ = event->position() - *panStart_;
            panStart_.reset();
            unsetCursor();
            update();
            event->accept();
            return;
        }
        if (!dragging_ || event->button() != Qt::LeftButton)
            return;
        end_ = sourcePoint(event->position());
        customEnd_ = customPoint(event->position());
        dragging_ = false;
        if (custom) {
            const auto bounds = customBounds().toAlignedRect();
            const auto origin = QPoint(std::min(bounds.x(), image.width() - 1),
                std::min(bounds.y(), image.height() - 1));
            rectangles.push_back(QRect(origin, bounds.size().expandedTo({1, 1})).intersected(image.rect()));
        } else if (!all) {
            const auto bounds = dragCells();
            if (start_ == end_ && !cellAt(bounds.topLeft()).contains(start_)) {
                changed();
                return;
            }
            if (qint64(bounds.width()) * bounds.height() <= 100000)
                for (int y = bounds.top(); y <= bounds.bottom(); ++y)
                    for (int x = bounds.left(); x <= bounds.right(); ++x)
                        selected.insert({x, y});
            else
                all = bounds == QRect(QPoint(), count());
        }
        changed();
    }

private:
    QPointF imageOrigin() const
    {
        return QPointF(rect().center()) + pan_ - QPointF(image.width(), image.height()) * (zoom_ / 200.0);
    }

    void zoomAt(int percent, QPointF anchor)
    {
        if (percent == zoom_)
            return;
        fitted_ = false;
        pan_ = zoomedPan(pan_, rect().center(), anchor, zoom_, percent);
        zoom_ = percent;
        if (zoomChanged)
            zoomChanged(zoom_);
        update();
    }

    QPoint sourcePoint(QPointF view) const
    {
        const auto position = (view - imageOrigin()) / (zoom_ / 100.0);
        return {std::clamp(int(position.x()), 0, image.width() - 1),
                std::clamp(int(position.y()), 0, image.height() - 1)};
    }

    QPointF customPoint(QPointF view) const
    {
        const auto position = (view - imageOrigin()) / (zoom_ / 100.0);
        const auto x = std::clamp(position.x(), 0.0, double(image.width()));
        const auto y = std::clamp(position.y(), 0.0, double(image.height()));
        return snapPixels ? QPointF(qRound(x), qRound(y)) : QPointF(x, y);
    }

    QRectF customBounds() const { return QRectF(customStart_, customEnd_).normalized(); }

    QRect dragCells() const
    {
        const auto dims = count();
        const auto stride = cell + gap;
        const auto index = [&](QPoint point) {
            return QPoint(std::clamp((point.x() - offset.x()) / stride.width(), 0, dims.width() - 1),
                          std::clamp((point.y() - offset.y()) / stride.height(), 0, dims.height() - 1));
        };
        return QRect(index(start_), index(end_)).normalized();
    }

    int zoom_ = 100;
    QPointF pan_;
    std::optional<QPointF> panStart_;
    bool fitted_ = true;
    bool dragging_ = false;
    QPoint start_, end_;
    QPointF customStart_, customEnd_;
};

AtlasEditor::AtlasEditor(VisualImages& images, const QStringList& assets, QWidget* parent)
    : QWidget(parent), images_(images)
{
    auto* layout = new QVBoxLayout(this);
    auto* sourceRow = new QHBoxLayout;
    asset_ = new QComboBox(this);
    asset_->setObjectName("atlasAsset");
    asset_->setEditable(true);
    asset_->setInsertPolicy(QComboBox::NoInsert);
    asset_->lineEdit()->setPlaceholderText(tr("Choose a registered image"));
    asset_->addItem({});
    for (const auto& asset : assets)
        if (images_.canRead(asset))
            asset_->addItem(asset);
    sourceRow->addWidget(new QLabel(tr("Image"), this));
    sourceRow->addWidget(asset_, 1);
    layout->addLayout(sourceRow);

    auto* tools = new QHBoxLayout;
    auto* modes = new QButtonGroup(this);
    auto* cells = visualButton(this, Icon::Grid, tr("Grid Selection"), "atlasGridMode");
    auto* rectangle = visualButton(this, Icon::Rectangle, tr("Custom Rectangle"), "atlasRectangleMode");
    for (auto* button : {cells, rectangle}) {
        button->setCheckable(true);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        tools->addWidget(button);
    }
    modes->addButton(cells, 0);
    modes->addButton(rectangle, 1);
    cells->setChecked(true);
    tools->addStretch();
    zoom_ = new QSpinBox(this);
    zoom_->setObjectName("atlasZoom");
    zoom_->setAccessibleName(tr("Zoom"));
    zoom_->setRange(10, 800);
    zoom_->setValue(100);
    zoom_->setSuffix("%");
    zoom_->setSingleStep(25);
    zoom_->setKeyboardTracking(false);
    tools->addWidget(zoom_);
    auto* fit = new QPushButton(icon(Icon::Fit), tr("Fit"), this);
    fit->setObjectName("atlasFit");
    tools->addWidget(fit);
    layout->addLayout(tools);

    auto* split = visualSplitter("atlasWorkspaceSplit", this);
    canvas_ = new AtlasCanvas(split);
    canvas_->setToolTip(tr("Scroll to zoom at the pointer. Middle-drag to pan."));
    split->addWidget(canvas_);
    auto* side = new QWidget(split);
    auto* sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);
    side->setMinimumWidth(225);
    auto* slicing = new QWidget(side);
    slicing->setObjectName("atlasSlicingPanel");
    slicing->setAttribute(Qt::WA_StyledBackground);
    auto* slicingLayout = new QVBoxLayout(slicing);
    slicingLayout->setContentsMargins(1, 1, 1, 1);
    slicingLayout->setSpacing(0);
    auto* slicingTitle = new QLabel(tr("Slicing"), slicing);
    slicingTitle->setObjectName("atlasSlicingTitle");
    slicingLayout->addWidget(slicingTitle);
    auto* gridFields = new QGridLayout;
    gridFields->setContentsMargins(8, 9, 8, 9);
    gridFields->setHorizontalSpacing(5);
    gridFields->setVerticalSpacing(7);
    gridFields->setColumnStretch(1, 1);
    gridFields->setColumnStretch(3, 1);
    const auto number = [&](const QString& label, const char* name, int minimum, int initial) {
        auto* box = new QSpinBox(slicing);
        box->setMinimumWidth(58);
        box->setObjectName(name);
        box->setAccessibleName(label);
        box->setRange(minimum, 32768);
        box->setValue(initial);
        box->setKeyboardTracking(false);
        return box;
    };
    const auto pair = [&](const QString& label, QSpinBox* x, QSpinBox* y) {
        const int row = gridFields->rowCount();
        auto* name = new QLabel(label, slicing);
        name->setBuddy(x);
        auto* separator = new QLabel(QStringLiteral("×"), slicing);
        separator->setAlignment(Qt::AlignCenter);
        gridFields->addWidget(name, row, 0);
        gridFields->addWidget(x, row, 1);
        gridFields->addWidget(separator, row, 2);
        gridFields->addWidget(y, row, 3);
    };
    cellWidth_ = number(tr("Cell width"), "atlasCellWidth", 1, 32);
    cellHeight_ = number(tr("Cell height"), "atlasCellHeight", 1, 32);
    pair(tr("Cell size"), cellWidth_, cellHeight_);
    auto* offsetX = number(tr("Horizontal offset"), "atlasOffsetX", 0, 0);
    auto* offsetY = number(tr("Vertical offset"), "atlasOffsetY", 0, 0);
    pair(tr("Offset"), offsetX, offsetY);
    auto* gapX = number(tr("Horizontal gap"), "atlasGapX", 0, 0);
    auto* gapY = number(tr("Vertical gap"), "atlasGapY", 0, 0);
    pair(tr("Gap"), gapX, gapY);
    slicingLayout->addLayout(gridFields);
    sideLayout->addWidget(slicing);
    auto* snap = new QCheckBox(tr("Snap to pixels"), side);
    snap->setObjectName("atlasSnapPixels");
    snap->setChecked(true);
    snap->setEnabled(false);
    snap->setToolTip(tr("Align custom rectangle edges to the nearest image pixels."));
    sideLayout->addWidget(snap);

    auto* selectionTools = new QHBoxLayout;
    auto* select = new QPushButton(icon(Icon::Select), tr("Select All"), side);
    select->setObjectName("atlasSelectAll");
    auto* clear = new QPushButton(tr("Clear"), side);
    clear->setToolTip(tr("Clear selection"));
    selectionTools->addWidget(select);
    selectionTools->addWidget(clear);
    sideLayout->addLayout(selectionTools);
    selection_ = new QLabel(side);
    selection_->setWordWrap(true);
    sideLayout->addWidget(selection_);
    sideLayout->addStretch();
    sideLayout->addWidget(new QLabel(tr("New frames"), side));
    prefix_ = new QLineEdit(side);
    prefix_->setObjectName("atlasFramePrefix");
    prefix_->setPlaceholderText(tr("Frame name prefix"));
    prefix_->setText("frame");
    sideLayout->addWidget(prefix_);
    skipTransparent_ = new QCheckBox(tr("Skip transparent cells"), side);
    skipTransparent_->setObjectName("atlasSkipTransparent");
    skipTransparent_->setChecked(true);
    sideLayout->addWidget(skipTransparent_);
    add_ = new QPushButton(icon(Icon::Add), tr("Add Frames"), side);
    add_->setObjectName("atlasAddFrames");
    sideLayout->addWidget(add_);
    split->addWidget(side);
    split->setStretchFactor(0, 1);
    split->setSizes({660, 220});
    layout->addWidget(split, 1);
    auto* controls = new QLabel(tr("Drag to select frames · Wheel to zoom · Middle-drag to pan"), this);
    controls->setWordWrap(true);
    layout->addWidget(controls);

    const auto configure = [=, this] {
        canvas_->cell = {cellWidth_->value(), cellHeight_->value()};
        canvas_->offset = {offsetX->value(), offsetY->value()};
        canvas_->gap = {gapX->value(), gapY->value()};
        canvas_->custom = rectangle->isChecked();
        for (auto* control : {cellWidth_, cellHeight_, offsetX, offsetY, gapX, gapY})
            control->setEnabled(!canvas_->custom);
        select->setEnabled(!canvas_->custom);
        snap->setEnabled(canvas_->custom);
        canvas_->resetSelection();
    };
    for (auto* control : {cellWidth_, cellHeight_, offsetX, offsetY, gapX, gapY})
        connect(control, &QSpinBox::valueChanged, this, configure);
    connect(modes, &QButtonGroup::idToggled, this, [configure](int, bool checked) { if (checked) configure(); });
    connect(snap, &QCheckBox::toggled, canvas_, [this](bool enabled) { canvas_->snapPixels = enabled; canvas_->update(); });
    connect(zoom_, &QSpinBox::valueChanged, canvas_, &AtlasCanvas::setZoom);
    connect(fit, &QPushButton::clicked, canvas_, &AtlasCanvas::fit);
    canvas_->zoomChanged = [this](int percent) {
        const QSignalBlocker guard(zoom_);
        zoom_->setValue(percent);
    };
    connect(asset_, &QComboBox::currentIndexChanged, this, &AtlasEditor::loadAsset);
    connect(asset_->lineEdit(), &QLineEdit::editingFinished, this, &AtlasEditor::loadAsset);
    connect(select, &QPushButton::clicked, this, [this] {
        canvas_->all = true;
        canvas_->selected.clear();
        canvas_->changed();
    });
    connect(clear, &QPushButton::clicked, canvas_, &AtlasCanvas::resetSelection);
    connect(prefix_, &QLineEdit::textChanged, this, &AtlasEditor::updateSelection);
    connect(add_, &QPushButton::clicked, this, &AtlasEditor::importFrames);
    canvas_->selectionChanged = [this] { updateSelection(); };
    loadAsset();
}

void AtlasEditor::showTable(const data::Table* table)
{
    const bool switched = tableName_ != (table ? table->name : QString{});
    table_ = table;
    tableName_ = table ? table->name : QString{};
    if (switched && table && !table->rows.empty() && visualColumn(*table, "asset") >= 0) {
        const auto& row = table->rows.front();
        const auto asset = row.value(visualColumn(*table, "asset"));
        if (!asset.isEmpty() && asset_->findText(asset) < 0)
            asset_->addItem(asset);
        if (!asset.isEmpty())
            asset_->setCurrentText(asset);
        const auto frame = images_.frame(*table, row).source;
        if (frame.isValid()) {
            cellWidth_->setValue(frame.width());
            cellHeight_->setValue(frame.height());
        }
    }
    if (switched)
        canvas_->resetSelection();
    loadAsset();
}

void AtlasEditor::loadAsset()
{
    const auto path = asset_->currentText().trimmed();
    const auto image = images_.image(path);
    const bool changed = canvas_->image.cacheKey() != image.cacheKey();
    canvas_->image = image;
    canvas_->existing.clear();
    if (table_) {
        const auto index = visualColumn(*table_, "asset");
        if (index >= 0)
            for (const auto& row : table_->rows)
                if (row.value(index) == path)
                    canvas_->existing.append(images_.frame(*table_, row).source);
    }
    if (changed) {
        canvas_->fit();
        canvas_->resetSelection();
    } else {
        canvas_->changed();
    }
}

void AtlasEditor::updateSelection()
{
    const auto count = canvas_->selectionCount();
    add_->setEnabled(table_ && !prefix_->text().trimmed().isEmpty() && count > 0 && count <= 100000);
    selection_->setText(count > 100000 ? tr("Select up to 100,000 cells per batch.") :
        tr("%1 selected · Drag to select a range. Ctrl adds to the selection.").arg(count));
}

void AtlasEditor::importFrames()
{
    if (!table_ || !addFrames)
        return;
    auto candidates = canvas_->rectangles;
    if (canvas_->all) {
        const auto size = canvas_->count();
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x)
                candidates.append(canvas_->cellAt({x, y}));
    } else {
        auto cells = canvas_->selected.values();
        std::ranges::sort(cells, [](QPoint a, QPoint b) { return a.y() == b.y() ? a.x() < b.x() : a.y() < b.y(); });
        for (const auto point : cells)
            candidates.append(canvas_->cellAt(point));
    }
    if (skipTransparent_->isChecked() && canvas_->image.hasAlphaChannel()) {
        const auto image = canvas_->image.convertToFormat(QImage::Format_ARGB32);
        erase_if(candidates, [&](const QRect& area) {
            for (int y = area.top(); y <= area.bottom(); ++y) {
                const auto* scan = reinterpret_cast<const QRgb*>(image.constScanLine(y));
                for (int x = area.left(); x <= area.right(); ++x)
                    if (qAlpha(scan[x]) != 0)
                        return false;
            }
            return true;
        });
    }
    if (candidates.isEmpty()) {
        selection_->setText(tr("The selected cells are transparent."));
        return;
    }
    addFrames(asset_->currentText().trimmed(), prefix_->text().trimmed(), candidates);
    canvas_->resetSelection();
}

namespace {

constexpr auto paletteMime = "application/x-flowlang-clip-frame";
constexpr auto sequenceMime = "application/x-flowlang-clip-sequence";

class FrameList final : public QListWidget {
public:
    explicit FrameList(bool sequence, QWidget* parent) : QListWidget(parent), sequence_(sequence)
    {
        setViewMode(QListView::IconMode);
        setMovement(QListView::Static);
        configureThumbnails(*this, {56, 56}, 116, sequence ? 2 : 1);
        const int cellHeight = gridSize().height();
        setSpacing(4);
        setUniformItemSizes(true);
        setDragEnabled(true);
        setSelectionMode(sequence ? SingleSelection : ExtendedSelection);
        if (sequence) {
            setFlow(QListView::LeftToRight);
            setWrapping(false);
            setHorizontalScrollMode(ScrollPerPixel);
            setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            setMinimumHeight(cellHeight + 24);
            setMaximumHeight(cellHeight + 40);
            setAcceptDrops(true);
            viewport()->setAcceptDrops(true);
            setDragDropMode(DragDrop);
        } else {
            setDragDropMode(DragOnly);
            setResizeMode(Adjust);
        }
    }

    std::function<void(QStringList, int)> insert;
    std::function<void(int, int)> move;

protected:
    void startDrag(Qt::DropActions) override
    {
        if (selectedItems().isEmpty())
            return;
        auto* mime = new QMimeData;
        if (sequence_) {
            mime->setData(sequenceMime, QByteArray::number(currentRow()));
        } else {
            QByteArray data;
            QDataStream stream(&data, QIODevice::WriteOnly);
            QStringList frames;
            for (int row = 0; row < count(); ++row)
                if (item(row)->isSelected())
                    frames.append(item(row)->data(Qt::UserRole).toString());
            stream << frames;
            mime->setData(paletteMime, data);
        }
        QDrag drag(this);
        drag.setMimeData(mime);
        const auto first = selectedItems().front()->icon();
        if (!first.isNull())
            drag.setPixmap(first.pixmap(iconSize()));
        drag.exec(sequence_ ? Qt::MoveAction : Qt::CopyAction);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        const int from = currentRow();
        if (sequence_ && move && from >= 0 && event->modifiers().testFlag(Qt::AltModifier)) {
            if (event->key() == Qt::Key_Left && from > 0) {
                move(from, from - 1);
                return;
            }
            if (event->key() == Qt::Key_Right && from + 1 < count()) {
                move(from, from + 2);
                return;
            }
        }
        QListWidget::keyPressEvent(event);
    }

    void dragEnterEvent(QDragEnterEvent* event) override { acceptDrag(event); }
    void dragMoveEvent(QDragMoveEvent* event) override { acceptDrag(event); }
    void dropEvent(QDropEvent* event) override
    {
        if (!acceptDrag(event))
            return;
        const auto point = event->position().toPoint();
        auto* hit = itemAt(point);
        int index = count();
        if (hit)
            index = row(hit) + (point.x() > visualItemRect(hit).center().x());
        if (event->source() == this) {
            bool valid = false;
            const int from = event->mimeData()->data(sequenceMime).toInt(&valid);
            if (valid && from >= 0 && from < count() && move)
                move(from, index);
        } else if (insert) {
            QDataStream stream(event->mimeData()->data(paletteMime));
            QStringList frames;
            stream >> frames;
            if (stream.status() == QDataStream::Ok)
                insert(std::move(frames), index);
        }
    }

private:
    bool acceptDrag(QDropEvent* event) const
    {
        const bool shifting = event->source() == this && event->mimeData()->hasFormat(sequenceMime);
        const auto* source = qobject_cast<QListWidget*>(event->source());
        const bool adding = source && source->objectName() == "clipFramePalette" && event->mimeData()->hasFormat(paletteMime);
        if (sequence_ && (shifting || adding)) {
            event->setDropAction(shifting ? Qt::MoveAction : Qt::CopyAction);
            event->accept();
            return true;
        }
        event->ignore();
        return false;
    }
    bool sequence_;
};

class ClipImage final : public QWidget {
public:
    explicit ClipImage(QWidget* parent) : QWidget(parent) { setMinimumHeight(110); }
    VisualFrame frame;

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), palette().brush(QPalette::Base));
        if (!frame.source.isValid() || !frame.image.rect().contains(frame.source)) {
            painter.drawText(rect(), Qt::AlignCenter, tr("Add frames to preview the clip."));
            return;
        }
        const auto size = QSizeF(frame.source.size()).scaled(QSizeF(width() - 12, height() - 12), Qt::KeepAspectRatio);
        painter.drawImage(QRectF(rect().center() - QPointF(size.width(), size.height()) / 2, size),
            frame.image, frame.source);
    }
};

} // namespace

class ClipTimeline final : public QSlider {
public:
    explicit ClipTimeline(QWidget* parent) : QSlider(Qt::Horizontal, parent)
    {
        setMinimumHeight(36);
        setRange(0, 10000);
    }

    void setFrames(const std::vector<double>& starts, double duration)
    {
        starts_ = starts;
        duration_ = duration;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        const QRect band = rect().adjusted(6, 5, -7, -6);
        painter.fillRect(band, palette().color(QPalette::Base));
        if (duration_ <= 0 || band.width() <= 0)
            return;
        for (std::size_t i = 0; i < starts_.size(); ++i) {
            const int from = band.left() + qRound(starts_[i] / duration_ * band.width());
            const int end = band.left() + qRound((i + 1 == starts_.size() ? duration_ : starts_[i + 1]) / duration_ * band.width());
            const QRect segment(from, band.top(), std::max(1, end - from - 1), band.height());
            const auto base = palette().color(i % 2 ? QPalette::AlternateBase : QPalette::Midlight);
            painter.fillRect(segment, base);
            if (segment.width() > 21) {
                painter.setPen(palette().color(QPalette::Text));
                painter.drawText(segment, Qt::AlignCenter, QString::number(i + 1));
            }
        }
        const auto ink = palette().color(QPalette::Highlight);
        const int at = band.left() + qRound(double(value()) / maximum() * band.width());
        painter.setPen(QPen(ink, 2));
        painter.drawLine(at, band.top() - 2, at, band.bottom() + 2);
        painter.setBrush(ink);
        painter.drawPolygon(QPolygon{QPoint(at - 4, 2), QPoint(at + 4, 2), QPoint(at, 7)});
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton) {
            setSliderDown(true);
            movePlayhead(event->position().x());
            event->accept();
        } else {
            QSlider::mousePressEvent(event);
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (isSliderDown())
            movePlayhead(event->position().x());
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && isSliderDown()) {
            movePlayhead(event->position().x());
            setSliderDown(false);
        }
    }

private:
    void movePlayhead(qreal x)
    {
        setValue(qRound((x - 6) / qMax(1, width() - 13) * maximum()));
    }

    std::vector<double> starts_;
    double duration_ = 0;
};

class ClipControls final : public QWidget {
public:
    ClipControls(VisualImages& images, ClipEditor& editor) : QWidget(&editor), images_(images), editor_(editor)
    {
        auto* layout = new QVBoxLayout(this);
        auto* settings = new QHBoxLayout;
        clips_ = new QComboBox(this);
        clips_->setObjectName("clipNames");
        settings->addWidget(new QLabel(tr("Clip"), this));
        settings->addWidget(clips_, 1);
        newClip_ = new QPushButton(tr("New Clip…"), this);
        newClip_->setObjectName("clipNew");
        settings->addWidget(newClip_);
        rename_ = new QPushButton(tr("Rename…"), this);
        settings->addWidget(rename_);
        loop_ = new QCheckBox(tr("Loop"), this);
        loop_->setObjectName("clipLoop");
        settings->addWidget(loop_);
        layout->addLayout(settings);

        auto* split = visualSplitter("clipWorkspaceSplit", this);
        auto* paletteSide = new QWidget(split);
        auto* paletteLayout = new QVBoxLayout(paletteSide);
        paletteLayout->setContentsMargins(0, 0, 0, 0);
        paletteLayout->addWidget(new QLabel(tr("Atlas Frames"), paletteSide));
        search_ = frameSearch("clipFrameSearch", paletteSide);
        paletteLayout->addWidget(search_);
        palette_ = new FrameList(false, paletteSide);
        palette_->setObjectName("clipFramePalette");
        paletteLayout->addWidget(palette_, 1);
        split->addWidget(paletteSide);
        auto* playback = new QWidget(split);
        auto* playbackLayout = new QVBoxLayout(playback);
        playbackLayout->setContentsMargins(0, 0, 0, 0);
        preview_ = new ClipImage(playback);
        playbackLayout->addWidget(preview_, 1);
        auto* transport = new QHBoxLayout;
        play_ = new QPushButton(tr("Play"), playback);
        play_->setObjectName("clipPlay");
        transport->addWidget(play_);
        auto* restart = visualButton(playback, Icon::Previous, tr("Go to Start"), "clipStart");
        auto* previous = visualButton(playback, Icon::ChevronLeft, tr("Previous Frame"), "clipPrevious");
        auto* next = visualButton(playback, Icon::Next, tr("Next Frame"), "clipNext");
        transport->insertWidget(0, restart);
        transport->insertWidget(1, previous);
        transport->addWidget(next);
        auto* speed = new QComboBox(playback);
        speed->setObjectName("clipPreviewSpeed");
        speed->setAccessibleName(tr("Preview speed"));
        for (double rate : {0.25, 0.5, 1.0, 1.5, 2.0})
            speed->addItem(tr("%1×").arg(rate), rate);
        speed->setCurrentIndex(2);
        transport->addWidget(speed);
        transport->addStretch();
        scrub_ = new ClipTimeline(playback);
        scrub_->setObjectName("clipScrub");
        scrub_->setAccessibleName(tr("Clip playhead"));

        timeLabel_ = new QLabel(playback);
        transport->addWidget(timeLabel_);
        playbackLayout->addLayout(transport);
        playbackLayout->addWidget(scrub_);
        connect(restart, &QToolButton::clicked, this, [this] { setPlaying(false); seek(0); });
        const auto step = [this](int direction) {
            if (starts_.empty())
                return;
            const int frame = int(std::upper_bound(starts_.begin(), starts_.end(), elapsed_) - starts_.begin()) - 1;
            const int nextFrame = std::clamp(frame + direction, 0, int(starts_.size()) - 1);
            setPlaying(false);
            seek(starts_[nextFrame]);
        };
        connect(previous, &QToolButton::clicked, this, [step] { step(-1); });
        connect(next, &QToolButton::clicked, this, [step] { step(1); });
        split->addWidget(playback);
        split->setSizes({420, 270});
        layout->addWidget(split, 1);

        auto* sequenceControls = new QHBoxLayout;
        append_ = new QPushButton(tr("Add Selected Frames"), this);
        append_->setObjectName("clipAddFrames");
        sequenceControls->addWidget(append_);
        remove_ = new QPushButton(tr("Remove Frame"), this);
        sequenceControls->addWidget(remove_);
        sequenceControls->addStretch();
        defaultSeconds_ = secondsControl(this, "clipDefaultSeconds", tr("Default frame duration"));
        sequenceControls->addWidget(new QLabel(tr("Default"), this));
        sequenceControls->addWidget(defaultSeconds_);
        frameSeconds_ = secondsControl(this, "clipFrameSeconds", tr("Selected frame duration"));
        sequenceControls->addWidget(new QLabel(tr("Selected"), this));
        sequenceControls->addWidget(frameSeconds_);
        layout->addLayout(sequenceControls);
        frames_ = new FrameList(true, this);
        frames_->setObjectName("clipFrames");
        frames_->setAccessibleName(tr("Clip frame sequence"));
        frames_->setToolTip(tr("Drag frames to reorder them, or press Alt and an arrow key."));
        layout->addWidget(frames_);
        auto* timer = new QTimer(this);
        timer->start(20);

        connect(clips_, &QComboBox::currentTextChanged, this, [this] {
            setPlaying(false);
            elapsed_ = 0;
            rebuildSequence(0);
        });
        connect(newClip_, &QPushButton::clicked, this, [this] { nameClip(false); });
        connect(rename_, &QPushButton::clicked, this, [this] { nameClip(true); });
        connect(append_, &QPushButton::clicked, this, [this] {
            QStringList keys;
            for (int i = 0; i < palette_->count(); ++i)
                if (palette_->item(i)->isSelected())
                    keys.append(palette_->item(i)->data(Qt::UserRole).toString());
            addFrames(keys, int(indices_.size()));
        });
        connect(palette_, &QListWidget::itemDoubleClicked, this, [this](const QListWidgetItem* item) {
            addFrames({item->data(Qt::UserRole).toString()}, int(indices_.size()));
        });
        connect(palette_, &QListWidget::itemSelectionChanged, this, [this] { updateControls(); });
        connect(search_, &QLineEdit::textChanged, this, [this](const QString& query) {
            const QSignalBlocker guard(palette_);
            filterFramePalette(*palette_, query);
            updateControls();
        });
        frames_->insert = [this](const QStringList& keys, int to) { addFrames(keys, to); };
        frames_->move = [this](int from, int to) { moveFrame(from, to); };
        connect(frames_, &QListWidget::currentRowChanged, this, [this](int row) {
            updateControls();
            if (row >= 0) {
                setPlaying(false);
                seek(starts_[row]);
            }
        });
        connect(remove_, &QPushButton::clicked, this, [this] {
            const auto selected = frames_->currentRow();
            if (selected >= 0 && editor_.changeRows) {
                auto rows = table_->rows;
                rows.erase(rows.begin() + indices_[selected]);
                editor_.changeRows(std::move(rows), tr("Remove animation frame"));
                frames_->setCurrentRow(std::min(selected, frames_->count() - 1));
            }
        });
        connect(frameSeconds_, &QDoubleSpinBox::valueChanged, this, [this](double duration) {
            const auto selected = frames_->currentRow();
            if (selected >= 0 && editor_.changeRows) {
                auto rows = table_->rows;
                rows[indices_[selected]][seconds_] = QString::number(duration, 'g', 12);
                editor_.changeRows(std::move(rows), tr("Change frame duration"));
            }
        });
        connect(defaultSeconds_, &QDoubleSpinBox::valueChanged, this, [this](double duration) {
            if (table_)
                defaults_[table_->name][clips_->currentText()] = duration;
        });
        connect(loop_, &QCheckBox::toggled, this, [this](bool looping) {
            if (!table_)
                return;
            loopDefaults_[table_->name][clips_->currentText()] = looping;
            if (indices_.empty() || !editor_.changeRows)
                return;
            auto rows = table_->rows;
            for (const auto index : indices_)
                rows[index][loopField_] = looping ? "true" : "false";
            editor_.changeRows(std::move(rows), tr("Change clip looping"));
        });
        connect(play_, &QPushButton::clicked, this, [this] {
            if (!playing_ && elapsed_ >= duration_)
                seek(0);
            setPlaying(!playing_);
        });
        connect(scrub_, &QSlider::valueChanged, this, [this](int value) {
            setPlaying(false);
            seek(duration_ * value / scrub_->maximum());
        });
        connect(timer, &QTimer::timeout, this, [this, speed] {
            if (!playing_ || duration_ <= 0)
                return;
            if (!isVisible()) {
                setPlaying(false);
                return;
            }
            const double next = elapsed_ + clock_.restart() * speed->currentData().toDouble() / 1000.0;
            if (next >= duration_ && !loop_->isChecked())
                setPlaying(false);
            seek(next >= duration_ && loop_->isChecked() ? std::fmod(next, duration_) : next);
        });
    }

    void showTable(const data::Table* table, const data::Table* atlas)
    {
        if (!table && !table_)
            return;
        const bool changed = tableName_ != (table ? table->name : QString{});
        const auto selectedClip = changed ? QString{} : clips_->currentText();
        const int selectedFrame = changed ? 0 : frames_->currentRow();
        table_ = table;
        atlas_ = atlas;
        tableName_ = table ? table->name : QString{};
        clip_ = table ? visualColumn(*table, "clip") : -1;
        frame_ = table ? visualColumn(*table, "frame") : -1;
        key_ = table ? visualColumn(*table, table->key) : -1;
        seconds_ = table ? visualColumn(*table, "seconds") : -1;
        loopField_ = table ? visualColumn(*table, "loop") : -1;
        auto names = clipNames();
        if (!selectedClip.isEmpty() && !names.contains(selectedClip))
            names.append(selectedClip);
        {
            const QSignalBlocker guard(clips_);
            clips_->clear();
            clips_->addItems(names);
            if (!selectedClip.isEmpty())
                clips_->setCurrentText(selectedClip);
        }
        rebuildPalette();
        rebuildSequence(std::max(0, selectedFrame));
    }

private:
    bool validSchema() const
    {
        return table_ && std::min({clip_, frame_, key_, seconds_, loopField_}) >= 0;
    }

    QDoubleSpinBox* secondsControl(QWidget* parent, const char* name, const QString& label)
    {
        auto* value = new QDoubleSpinBox(parent);
        value->setObjectName(name);
        value->setAccessibleName(label);
        value->setDecimals(6);
        value->setRange(0.000001, 1000000);
        value->setSingleStep(0.01);
        value->setValue(0.1);
        value->setSuffix(tr(" s"));
        value->setKeyboardTracking(false);
        return value;
    }

    QStringList clipNames() const
    {
        QStringList result;
        if (validSchema())
            for (const auto& row : table_->rows) {
                const auto name = row.value(clip_);
                if (!name.isEmpty() && !result.contains(name))
                    result.append(name);
            }
        return result;
    }

    void rebuildPalette()
    {
        const auto name = atlas_ ? atlas_->name : QString{};
        if (paletteAtlas_ == name && (!atlas_ || paletteRows_ == atlas_->rows))
            return;
        paletteAtlas_ = name;
        paletteRows_ = atlas_ ? atlas_->rows : std::vector<QStringList>{};
        QStringList selection;
        for (const auto* item : palette_->selectedItems())
            selection.append(item->data(Qt::UserRole).toString());
        const QSignalBlocker guard(palette_);
        palette_->clear();
        if (atlas_ && visualColumn(*atlas_, atlas_->key) >= 0) {
            const auto key = visualColumn(*atlas_, atlas_->key);
            for (const auto& row : atlas_->rows) {
                const auto name = row.value(key);
                if (name.isEmpty())
                    continue;
                auto* item = new QListWidgetItem(images_.frame(*atlas_, row).thumbnail(), name, palette_);
                item->setData(Qt::UserRole, name);
                item->setToolTip(name);
                item->setSelected(selection.contains(name));
            }
        }
        filterFramePalette(*palette_, search_->text());
    }

    void rebuildSequence(int selection)
    {
        setPlaying(false);
        indices_.clear();
        starts_.clear();
        clipImages_.clear();
        duration_ = 0;
        const QString clipName = clips_->currentText();
        const QSignalBlocker framesGuard(frames_);
        const QSignalBlocker loopGuard(loop_);
        const QSignalBlocker defaultGuard(defaultSeconds_);
        frames_->clear();
        if (validSchema() && !clipName.isEmpty())
            for (std::size_t index = 0; index < table_->rows.size(); ++index) {
                const auto& row = table_->rows[index];
                if (row.value(clip_) != clipName)
                    continue;
                const auto frame = row.value(frame_);
                const auto seconds = row.value(seconds_);
                indices_.push_back(index);
                starts_.push_back(duration_);
                const double value = seconds.toDouble();
                if (value > 0 && std::isfinite(duration_ + value))
                    duration_ += value;
                clipImages_.push_back(images_.resolve(atlas_, frame));
                auto* item = new QListWidgetItem(clipImages_.back().thumbnail(),
                    tr("%1\n%2 s").arg(frame, seconds), frames_);
                item->setToolTip(item->text());
            }
        frames_->setCurrentRow(std::min(selection, frames_->count() - 1));
        const bool loop = !indices_.empty() ? table_->rows[indices_.front()].value(loopField_) == "true" :
            loopDefaults_.value(tableName_).value(clipName, true);
        loop_->setChecked(loop);
        defaultSeconds_->setValue(defaults_.value(tableName_).value(clipName, 0.1));
        updateControls();
        seek(frames_->currentRow() < 0 ? 0.0 : starts_[frames_->currentRow()]);
    }

    void updateControls()
    {
        const bool hasClip = validSchema() && !clips_->currentText().isEmpty();
        const bool hasFrame = hasClip && frames_->currentRow() >= 0;
        newClip_->setEnabled(validSchema());
        rename_->setEnabled(hasClip);
        loop_->setEnabled(hasClip);
        append_->setEnabled(hasClip && !palette_->selectedItems().isEmpty());
        remove_->setEnabled(hasFrame);
        defaultSeconds_->setEnabled(hasClip);
        frameSeconds_->setEnabled(hasFrame);
        play_->setEnabled(hasFrame && duration_ > 0);
        scrub_->setEnabled(hasFrame && duration_ > 0);
        scrub_->setFrames(starts_, duration_);
        if (hasFrame) {
            const QSignalBlocker guard(frameSeconds_);
            frameSeconds_->setValue(table_->rows[indices_[frames_->currentRow()]].value(seconds_).toDouble());
        }
    }

    void nameClip(bool rename)
    {
        if (!validSchema())
            return;
        const auto old = clips_->currentText();
        bool confirmed = false;
        const auto name = QInputDialog::getText(this, rename ? tr("Rename Clip") : tr("New Clip"),
            tr("Name"), QLineEdit::Normal, rename ? old : QString{}, &confirmed).trimmed();
        if (!confirmed || name.isEmpty() || (rename && name == old))
            return;
        if (clips_->findText(name) >= 0) {
            timeLabel_->setText(tr("That clip already exists."));
            return;
        }
        if (rename && !indices_.empty() && editor_.changeRows) {
            auto rows = table_->rows;
            for (const auto index : indices_)
                rows[index][clip_] = name;
            {
                const QSignalBlocker guard(clips_);
                clips_->setItemText(clips_->currentIndex(), name);
            }
            editor_.changeRows(std::move(rows), tr("Rename clip"));
        } else {
            if (rename) {
                clips_->setItemText(clips_->currentIndex(), name);
            } else {
                clips_->addItem(name);
                clips_->setCurrentText(name);
            }
        }
    }

    void addFrames(const QStringList& keys, int before)
    {
        if (!validSchema() || !atlas_ || keys.isEmpty() || !editor_.changeRows || clips_->currentText().isEmpty())
            return;
        auto rows = table_->rows;
        auto position = before < int(indices_.size()) ? indices_[before] :
            indices_.empty() ? rows.size() : indices_.back() + 1;
        QSet<QString> ids;
        for (const auto& row : rows)
            ids.insert(row.value(key_));
        int next = 1;
        for (const auto& frame : keys) {
            if (images_.resolve(atlas_, frame).image.isNull())
                continue;
            QString id;
            do {
                id = QStringLiteral("%1-%2").arg(clips_->currentText()).arg(next++, 2, 10, QChar('0'));
            } while (ids.contains(id));
            ids.insert(id);
            QStringList row;
            for (const auto& column : table_->columns) {
                const auto type = builtinType(column.type.toStdString());
                row.append(column.type == "bool" ? "false" :
                    type && *type != Type::String && *type != Type::Void ? "0" : "");
            }
            row[key_] = id;
            row[clip_] = clips_->currentText();
            row[frame_] = frame;
            row[seconds_] = QString::number(defaultSeconds_->value(), 'g', 12);
            row[loopField_] = loop_->isChecked() ? "true" : "false";
            rows.insert(rows.begin() + position++, std::move(row));
        }
        if (rows.size() != table_->rows.size()) {
            editor_.changeRows(std::move(rows), tr("Add animation frames"));
            frames_->setCurrentRow(std::min(before, frames_->count() - 1));
        }
    }

    void moveFrame(int from, int before)
    {
        if (!editor_.changeRows || from == before || from + 1 == before)
            return;
        auto rows = table_->rows;
        const auto source = indices_[from];
        auto target = before < int(indices_.size()) ? indices_[before] : indices_.back() + 1;
        auto row = std::move(rows[source]);
        rows.erase(rows.begin() + source);
        if (source < target)
            --target;
        rows.insert(rows.begin() + target, std::move(row));
        editor_.changeRows(std::move(rows), tr("Reorder animation frames"));
        frames_->setCurrentRow(before - (from < before));
    }

    void setPlaying(bool playing)
    {
        playing_ = playing;
        play_->setText(playing ? tr("Pause") : tr("Play"));
        clock_.restart();
    }

    void seek(double time)
    {
        elapsed_ = std::clamp(time, 0.0, duration_);
        timeLabel_->setText(tr("%1 / %2 s").arg(elapsed_, 0, 'f', 2).arg(duration_, 0, 'f', 2));
        const QSignalBlocker guard(scrub_);
        scrub_->setValue(duration_ > 0 ? int(elapsed_ / duration_ * scrub_->maximum()) : 0);
        preview_->frame = {};
        if (!indices_.empty()) {
            const auto it = std::upper_bound(starts_.begin(), starts_.end(), elapsed_);
            const auto selected = std::max<std::ptrdiff_t>(0, it - starts_.begin() - 1);
            preview_->frame = clipImages_[selected];
        }
        preview_->update();
    }

    VisualImages& images_;
    ClipEditor& editor_;
    const data::Table* table_ = nullptr;
    const data::Table* atlas_ = nullptr;
    QString tableName_;
    QString paletteAtlas_;
    std::vector<QStringList> paletteRows_;
    std::vector<VisualFrame> clipImages_;
    qsizetype clip_ = -1, frame_ = -1, key_ = -1, seconds_ = -1, loopField_ = -1;
    std::vector<std::size_t> indices_;
    std::vector<double> starts_;
    QHash<QString, QHash<QString, double>> defaults_;
    QHash<QString, QHash<QString, bool>> loopDefaults_;
    QComboBox* clips_;
    FrameList* palette_;
    QLineEdit* search_;
    FrameList* frames_;
    ClipImage* preview_;
    QCheckBox* loop_;
    QDoubleSpinBox* defaultSeconds_;
    QDoubleSpinBox* frameSeconds_;
    QPushButton* newClip_;
    QPushButton* rename_;
    QPushButton* append_;
    QPushButton* remove_;
    QPushButton* play_;
    ClipTimeline* scrub_;
    QLabel* timeLabel_;
    QElapsedTimer clock_;
    bool playing_ = false;
    double duration_ = 0;
    double elapsed_ = 0;
};

ClipEditor::ClipEditor(VisualImages& images, QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    controls_ = new ClipControls(images, *this);
    layout->addWidget(controls_);
}

void ClipEditor::showTable(const data::Table* table, const data::Table* atlas)
{
    controls_->showTable(table, atlas);
}

} // namespace flow::studio
