#include "studio/pixelart.h"
#include "studio/dialog.h"

#include "studio/visualdata.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QSpinBox>
#include <QToolButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>
#include <utility>

namespace flow::studio {
namespace {

enum class Tool { Pencil, Erase, Fill, Dropper, Line, Rectangle, Ellipse, Select, Move, Pan };
constexpr int maxImageSide = 4096;
constexpr qsizetype historyBudget = 96 * 1024 * 1024;

class Canvas final : public QWidget {
public:
    Canvas(QImage image, QWidget* parent) : QWidget(parent), image_(std::move(image))
    {
        setObjectName("pixelCanvas");
        setMinimumSize(300, 260);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }

    const QImage& image() const { return image_; }
    QColor color(int slot) const { return colors_[slot]; }
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    bool hasSelection() const { return selection_.isValid(); }

    Tool tool = Tool::Pencil;
    bool grid = true;
    bool filled = false;
    int brushSize = 1;
    std::function<void()> changed;
    std::function<void(QPoint, double)> pointerChanged;

    void setColor(int slot, QColor color)
    {
        colors_[slot] = color;
        notify();
    }

    void swapColors()
    {
        std::swap(colors_[0], colors_[1]);
        notify();
    }

    void fit()
    {
        zoom_ = std::clamp(std::floor(std::min(double(width() - 40) / image_.width(),
            double(height() - 40) / image_.height())), 0.125, 32.0);
        if (image_.width() * zoom_ > width() || image_.height() * zoom_ > height())
            zoom_ = std::max(0.125, std::min(double(width() - 40) / image_.width(), double(height() - 40) / image_.height()));
        pan_ = {};
        pointerChanged({}, zoom_);
        update();
    }

    void selectAll() { selection_ = image_.rect(); notify(); }
    void deselect() { selection_ = {}; notify(); }

    void copy() const
    {
        if (hasSelection())
            QApplication::clipboard()->setImage(image_.copy(selection_));
    }

    void clearSelection()
    {
        if (!hasSelection())
            return;
        const auto prior = image_;
        {
            QPainter painter(&image_);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(selection_, Qt::transparent);
        }
        record(prior);
    }

    void paste()
    {
        const auto image = QApplication::clipboard()->image();
        if (image.isNull())
            return;
        const auto prior = image_;
        const auto at = hasSelection() ? selection_.topLeft() : QPoint();
        {
            QPainter painter(&image_);
            painter.drawImage(at, image);
        }
        selection_ = QRect(at, image.size()).intersected(image_.rect());
        record(prior);
    }

    void crop()
    {
        if (!hasSelection())
            return;
        const auto prior = image_;
        image_ = image_.copy(selection_);
        selection_ = {};
        fit();
        record(prior);
    }

    void resizeCanvas(QSize size)
    {
        if (size == image_.size())
            return;
        const auto prior = image_;
        QImage next(size, QImage::Format_ARGB32);
        if (next.isNull())
            return;
        next.fill(Qt::transparent);
        {
            QPainter painter(&next);
            painter.drawImage(0, 0, image_);
        }
        image_ = std::move(next);
        selection_ = {};
        fit();
        record(prior);
    }

    void mirror(bool horizontal)
    {
        const auto prior = image_;
        const auto region = hasSelection() ? selection_ : image_.rect();
        const auto pixels = image_.copy(region).flipped(horizontal ? Qt::Horizontal : Qt::Vertical);
        {
            QPainter painter(&image_);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.drawImage(region.topLeft(), pixels);
        }
        record(prior);
    }

    void undo() { restore(undo_, redo_); }
    void redo() { restore(redo_, undo_); }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        const auto c = palette();
        painter.fillRect(rect(), c.color(QPalette::Base));
        painter.setClipRect(rect());
        const auto area = canvasRect();
        QPixmap checker(16, 16);
        checker.fill(QColor("#c3c9d2"));
        {
            QPainter tiles(&checker);
            tiles.fillRect(0, 0, 8, 8, QColor("#eef0f4"));
            tiles.fillRect(8, 8, 8, 8, QColor("#eef0f4"));
        }
        painter.drawTiledPixmap(area, checker);
        painter.drawImage(area, image_);
        if (grid && zoom_ >= 9) {
            painter.setPen(QColor(40, 48, 66, 79));
            const auto visible = area.intersected(rect());
            const auto first = pixel(visible.topLeft());
            const auto last = pixel(visible.bottomRight()) + QPoint(1, 1);
            for (int x = std::max(0, first.x()); x <= std::min(image_.width(), last.x()); ++x)
                painter.drawLine(QPointF(area.left() + x * zoom_, visible.top()), QPointF(area.left() + x * zoom_, visible.bottom()));
            for (int y = std::max(0, first.y()); y <= std::min(image_.height(), last.y()); ++y)
                painter.drawLine(QPointF(visible.left(), area.top() + y * zoom_), QPointF(visible.right(), area.top() + y * zoom_));
        }
        painter.setPen(c.color(QPalette::Mid));
        painter.drawRect(area);
        if (selection_.isValid()) {
            const QRectF bounds(area.topLeft() + QPointF(selection_.topLeft()) * zoom_, QSizeF(selection_.size()) * zoom_);
            painter.setPen(QPen(Qt::black, 2, Qt::SolidLine));
            painter.drawRect(bounds);
            painter.setPen(QPen(Qt::white, 1, Qt::DashLine));
            painter.drawRect(bounds);
        }
        if (hover_ && image_.rect().contains(*hover_) && !panning_ && !drawing_) {
            painter.setPen(c.color(QPalette::Highlight));
            painter.drawRect(QRectF(area.topLeft() + QPointF(*hover_) * zoom_, QSizeF(zoom_, zoom_)));
        }
    }

    void wheelEvent(QWheelEvent* event) override
    {
        const auto delta = event->angleDelta().y();
        if (!delta || drawing_)
            return;
        const auto old = zoom_;
        zoom_ = std::clamp(zoom_ * std::pow(1.25, delta / 120.0), 0.125, 96.0);
        const auto cursor = event->position() - QPointF(rect().center());
        pan_ = cursor - (cursor - pan_) * (zoom_ / old);
        pointerChanged(pixel(event->position()), zoom_);
        event->accept();
        update();
    }

    void leaveEvent(QEvent*) override { hover_.reset(); update(); }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (drawing_ || panning_)
            return;
        setFocus();
        if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && tool == Tool::Pan)) {
            panning_ = event->button();
            lastPan_ = event->position();
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)
            return;
        const auto at = pixel(event->position());
        if (!image_.rect().contains(at))
            return;
        const int slot = event->button() == Qt::RightButton ? 1 : 0;
        if (tool == Tool::Dropper) {
            setColor(slot, image_.pixelColor(at));
            return;
        }
        if (tool == Tool::Move && !selection_.contains(at))
            return;
        start_ = last_ = at;
        drawing_ = event->button();
        strokeTool_ = tool;
        ink_ = tool == Tool::Erase ? QRgb(0) : colors_[slot].rgba();
        before_ = image_;
        selectionBefore_ = selection_;
        if (tool == Tool::Fill) {
            fill(at);
            drawing_.reset();
            record(std::exchange(before_, {}));
        } else {
            draw(at);
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (panning_) {
            pan_ += event->position() - lastPan_;
            lastPan_ = event->position();
        }
        hover_ = pixel(event->position());
        pointerChanged(*hover_, zoom_);
        if (drawing_)
            draw(*hover_);
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (panning_ == event->button()) {
            pan_ += event->position() - lastPan_;
            panning_.reset();
            unsetCursor();
            update();
        }
        if (drawing_ != event->button())
            return;
        draw(pixel(event->position()));
        drawing_.reset();
        record(std::exchange(before_, {}));
    }

private:
    QRectF canvasRect() const
    {
        const QSizeF size = QSizeF(image_.size()) * zoom_;
        return {QPointF(rect().center()) + pan_ - QPointF(size.width(), size.height()) / 2, size};
    }

    QPoint pixel(QPointF position) const
    {
        const auto point = (position - canvasRect().topLeft()) / zoom_;
        return {int(std::floor(point.x())), int(std::floor(point.y()))};
    }

    QRect workingArea() const { return selectionBefore_.isValid() ? selectionBefore_ : image_.rect(); }

    void fill(QPoint at)
    {
        const auto region = workingArea();
        if (!region.contains(at))
            return;
        const auto original = image_.pixel(at);
        if (ink_ == original)
            return;
        std::vector<QPoint> queue{at};
        image_.setPixel(at, ink_);
        while (!queue.empty()) {
            const auto current = queue.back();
            queue.pop_back();
            for (const QPoint step : {QPoint(1, 0), QPoint(-1, 0), QPoint(0, 1), QPoint(0, -1)}) {
                const auto next = current + step;
                if (region.contains(next) && image_.pixel(next) == original) {
                    image_.setPixel(next, ink_);
                    queue.push_back(next);
                }
            }
        }
    }

    void draw(QPoint at)
    {
        at.setX(std::clamp(at.x(), 0, image_.width() - 1));
        at.setY(std::clamp(at.y(), 0, image_.height() - 1));
        const QRect bounds = QRect(start_, at).normalized();
        if (strokeTool_ == Tool::Select) {
            selection_ = bounds;
        } else if (strokeTool_ == Tool::Move) {
            auto movement = at - start_;
            motionBound(movement, selectionBefore_);
            image_ = before_;
            if (!movement.isNull()) {
                QPainter painter(&image_);
                painter.setCompositionMode(QPainter::CompositionMode_Source);
                painter.fillRect(selectionBefore_, Qt::transparent);
                painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
                painter.drawImage(selectionBefore_.topLeft() + movement, before_, selectionBefore_);
            }
            selection_ = selectionBefore_.translated(movement);
        } else if (strokeTool_ != Tool::Pan && strokeTool_ != Tool::Fill) {
            const bool freehand = strokeTool_ == Tool::Pencil || strokeTool_ == Tool::Erase;
            if (!freehand)
                image_ = before_;
            QPainter painter(&image_);
            painter.setClipRect(workingArea());
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            const auto color = QColor::fromRgba(ink_);
            if (freehand || strokeTool_ == Tool::Line) {
                painter.setPen(QPen(color, brushSize, Qt::SolidLine, Qt::SquareCap));
                const auto from = freehand ? last_ : start_;
                if (from == at)
                    painter.fillRect(QRect(at - QPoint(brushSize / 2, brushSize / 2), QSize(brushSize, brushSize)), color);
                else
                    painter.drawLine(from, at);
            } else {
                painter.setPen(filled ? QPen(Qt::NoPen) : QPen(color, brushSize));
                if (filled)
                    painter.setBrush(color);
                const auto outline = filled ? bounds : bounds.adjusted(0, 0, -1, -1);
                if (bounds.width() < 2 || bounds.height() < 2)
                    painter.fillRect(bounds, color);
                else if (strokeTool_ == Tool::Rectangle)
                    painter.drawRect(outline);
                else
                    painter.drawEllipse(outline);
            }
        }
        last_ = at;
        update();
    }

    void motionBound(QPoint& movement, const QRect& selection) const
    {
        movement.setX(std::clamp(movement.x(), -selection.left(), image_.width() - 1 - selection.right()));
        movement.setY(std::clamp(movement.y(), -selection.top(), image_.height() - 1 - selection.bottom()));
    }

    void record(QImage before)
    {
        if (before != image_) {
            redo_.clear();
            undo_.append(std::move(before));
            qsizetype size = 0;
            for (const auto& previous : undo_)
                size += previous.sizeInBytes();
            while (undo_.size() > 1 && (size > historyBudget || undo_.size() > 48)) {
                size -= undo_.front().sizeInBytes();
                undo_.removeFirst();
            }
        }
        notify();
    }

    void restore(QList<QImage>& from, QList<QImage>& to)
    {
        if (from.isEmpty() || drawing_)
            return;
        to.append(image_);
        image_ = from.takeLast();
        selection_ = {};
        notify();
    }

    void notify()
    {
        update();
        if (changed)
            changed();
    }

    QImage image_, before_;
    QList<QImage> undo_, redo_;
    QColor colors_[2]{QColor("#181b29"), QColor(Qt::transparent)};
    QRgb ink_ = 0;
    QPointF pan_, lastPan_;
    QRect selection_, selectionBefore_;
    QPoint start_, last_;
    std::optional<QPoint> hover_;
    std::optional<Qt::MouseButton> drawing_, panning_;
    Tool strokeTool_ = Tool::Pencil;
    double zoom_ = 1;
};

class PaletteSwatch final : public QToolButton {
public:
    explicit PaletteSwatch(QWidget* parent) : QToolButton(parent) {}
    std::function<void()> secondaryClick;

protected:
    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::RightButton && rect().contains(event->position().toPoint())) {
            if (secondaryClick)
                secondaryClick();
            event->accept();
            return;
        }
        QToolButton::mouseReleaseEvent(event);
    }
};

class PaintWindow final : public StudioDialog {
public:
    PaintWindow(QWidget& parent, QImage image, QString source, QString folder,
                const std::function<void(const QString&)>& saved)
        : StudioDialog(&parent), source_(std::move(source)), folder_(std::move(folder)), savedCallback_(saved),
          canvas_(new Canvas(std::move(image), this)), savedImage_(source_.isEmpty() ? QImage{} : canvas_->image())
    {
        setObjectName("pixelArtEditor");
        auto* layout = new QVBoxLayout(this);
        auto* tools = new QHBoxLayout;
        auto* group = new QButtonGroup(this);
        const std::pair<Icon, const char*> brushTools[]{{Icon::Pencil, "Pencil"}, {Icon::Eraser, "Eraser"},
            {Icon::Fill, "Fill"}, {Icon::Dropper, "Pick Color"}, {Icon::Line, "Line"}, {Icon::Rectangle, "Rectangle"},
            {Icon::Ellipse, "Ellipse"}, {Icon::Select, "Select"}, {Icon::Move, "Move Selection"}, {Icon::Hand, "Pan"}};
        for (int i = 0; i < int(std::size(brushTools)); ++i) {
            const auto& [glyph, label] = brushTools[i];
            auto* button = visualButton(this, glyph, tr(label));
            button->setObjectName(QStringLiteral("pixelTool%1").arg(i));
            button->setCheckable(true);
            group->addButton(button, i);
            tools->addWidget(button);
        }
        group->button(0)->setChecked(true);
        connect(group, &QButtonGroup::idClicked, this, [this](int id) { canvas_->tool = Tool(id); });
        tools->addSpacing(8);
        auto* size = new QSpinBox(this);
        size->setRange(1, 32);
        size->setSuffix(tr(" px"));
        size->setAccessibleName(tr("Brush size"));
        tools->addWidget(size);
        connect(size, &QSpinBox::valueChanged, this, [this](int value) { canvas_->brushSize = value; });
        auto* filled = new QCheckBox(tr("Fill Shapes"), this);
        tools->addWidget(filled);
        connect(filled, &QCheckBox::toggled, this, [this](bool value) { canvas_->filled = value; });
        tools->addStretch();
        auto* grid = new QCheckBox(tr("Pixel Grid"), this);
        grid->setChecked(true);
        tools->addWidget(grid);
        connect(grid, &QCheckBox::toggled, this, [this](bool value) { canvas_->grid = value; canvas_->update(); });
        auto* fit = visualButton(this, Icon::Fit, tr("Fit Canvas"), "pixelFit");
        tools->addWidget(fit);
        connect(fit, &QToolButton::clicked, canvas_, &Canvas::fit);
        layout->addLayout(tools);

        auto* edit = new QHBoxLayout;
        const auto command = [this, edit](const QString& title, QKeySequence key, auto callback) {
            auto* button = new QPushButton(title, this);
            edit->addWidget(button);
            connect(button, &QPushButton::clicked, this, callback);
            if (!key.isEmpty())
                connect(new QShortcut(key, this), &QShortcut::activated, this, callback);
            return button;
        };
        undo_ = command(tr("Undo"), QKeySequence::Undo, [this] { canvas_->undo(); });
        redo_ = command(tr("Redo"), QKeySequence::Redo, [this] { canvas_->redo(); });
        undo_->setObjectName("pixelUndo");
        redo_->setObjectName("pixelRedo");
        cut_ = command(tr("Cut"), QKeySequence::Cut, [this] { canvas_->copy(); canvas_->clearSelection(); });
        copy_ = command(tr("Copy"), QKeySequence::Copy, [this] { canvas_->copy(); });
        command(tr("Paste"), QKeySequence::Paste, [this] { canvas_->paste(); });
        crop_ = command(tr("Crop"), {}, [this] { canvas_->crop(); });
        command(tr("Resize Canvas…"), {}, [this] { chooseSize(); });
        command(tr("Flip H"), {}, [this] { canvas_->mirror(true); })->setToolTip(tr("Flip horizontally"));
        command(tr("Flip V"), {}, [this] { canvas_->mirror(false); })->setToolTip(tr("Flip vertically"));
        edit->addStretch();
        layout->addLayout(edit);
        connect(new QShortcut(QKeySequence::SelectAll, this), &QShortcut::activated, canvas_, &Canvas::selectAll);
        connect(new QShortcut(QKeySequence::Delete, this), &QShortcut::activated, canvas_, &Canvas::clearSelection);
        connect(new QShortcut(QKeySequence("Ctrl+D"), this), &QShortcut::activated, canvas_, &Canvas::deselect);
        connect(new QShortcut(QKeySequence("X"), this), &QShortcut::activated, canvas_, &Canvas::swapColors);
        layout->addWidget(canvas_, 1);

        auto* paletteBar = new QHBoxLayout;
        for (int slot = 0; slot < 2; ++slot) {
            auto* button = new QPushButton(slot == 0 ? tr("Left Color…") : tr("Right Color…"), this);
            button->setObjectName(slot == 0 ? "pixelLeftColor" : "pixelRightColor");
            colors_[slot] = button;
            paletteBar->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, slot] {
                const auto color = QColorDialog::getColor(canvas_->color(slot), this,
                    slot == 0 ? tr("Left Mouse Color") : tr("Right Mouse Color"), QColorDialog::ShowAlphaChannel);
                if (color.isValid())
                    canvas_->setColor(slot, color);
            });
        }
        auto* swap = new QPushButton(tr("Swap"), this);
        paletteBar->addWidget(swap);
        connect(swap, &QPushButton::clicked, canvas_, &Canvas::swapColors);
        paletteBar->addSpacing(10);
        for (const char* swatch : {"transparent", "#151826", "#ffffff", "#e75454", "#ff9a48", "#ffd55b", "#68b86f",
                                   "#46c6bc", "#528aea", "#8359d8", "#e879a2", "#855c44"}) {
            const QColor color = QString::fromLatin1(swatch) == "transparent" ? QColor(Qt::transparent) : QColor(swatch);
            auto* chip = new PaletteSwatch(this);
            chip->setFixedSize(24, 24);
            chip->setIcon(swatchIcon(color));
            chip->setProperty("pixelSwatch", QString::fromLatin1(swatch));
            chip->setToolTip(tr("%1 · Left or right click to assign").arg(QString::fromLatin1(swatch)));
            connect(chip, &QToolButton::clicked, this, [this, color] { canvas_->setColor(0, color); });
            chip->secondaryClick = [this, color] { canvas_->setColor(1, color); };
            paletteBar->addWidget(chip);
        }
        paletteBar->addStretch();
        layout->addLayout(paletteBar);

        auto* footer = new QHBoxLayout;
        status_ = new QLabel(this);
        status_->setObjectName("pixelStatus");
        footer->addWidget(status_, 1);
        position_ = new QLabel(this);
        footer->addWidget(position_);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::SaveAll | QDialogButtonBox::Close, this);
        auto* saveAs = buttons->button(QDialogButtonBox::SaveAll);
        saveAs->setText(tr("Save PNG As…"));
        buttons->button(QDialogButtonBox::Save)->setObjectName("pixelSave");
        footer->addWidget(buttons);
        connect(buttons->button(QDialogButtonBox::Save), &QPushButton::clicked, this, [this] { save(false); });
        connect(saveAs, &QPushButton::clicked, this, [this] { save(true); });
        connect(buttons, &QDialogButtonBox::rejected, this, &PaintWindow::reject);
        connect(new QShortcut(QKeySequence::Save, this), &QShortcut::activated, this, [this] { save(false); });
        layout->addLayout(footer);
        canvas_->changed = [this] { sync(); };
        canvas_->pointerChanged = [this](QPoint point, double zoom) {
            position_->setText(tr("%1, %2 px   ·   %3%").arg(point.x()).arg(point.y()).arg(qRound(zoom * 100)));
        };
        resize(960, 685);
        QTimer::singleShot(0, canvas_, &Canvas::fit);
        sync();
    }

    void reject() override
    {
        if (canvas_->image() != savedImage_) {
            const auto answer = QMessageBox::question(this, tr("Unsaved Image"), tr("Save your changes before closing?"),
                QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
            if (answer == QMessageBox::Cancel || (answer == QMessageBox::Save && !save(false)))
                return;
        }
        QDialog::reject();
    }

private:
    static QIcon swatchIcon(QColor color)
    {
        QPixmap pixels(18, 18);
        pixels.fill(QColor("#e7eaf0"));
        QPainter painter(&pixels);
        painter.fillRect(0, 0, 9, 9, QColor("#9a9fac"));
        painter.fillRect(9, 9, 9, 9, QColor("#9a9fac"));
        painter.fillRect(pixels.rect(), color);
        return QIcon(pixels);
    }

    void sync()
    {
        undo_->setEnabled(canvas_->canUndo());
        redo_->setEnabled(canvas_->canRedo());
        for (auto* button : {copy_, cut_, crop_})
            button->setEnabled(canvas_->hasSelection());
        for (int slot = 0; slot < 2; ++slot) {
            const auto color = canvas_->color(slot);
            colors_[slot]->setIcon(swatchIcon(color));
            colors_[slot]->setToolTip(color.alpha() ? color.name(QColor::HexArgb) : tr("Transparent"));
        }
        const auto name = source_.isEmpty() ? tr("Untitled") : QFileInfo(source_).fileName();
        setWindowTitle(tr("%1%2 · Pixel Art").arg(name, canvas_->image() != savedImage_ ? "*" : ""));
        status_->setText(tr("%1 × %2 pixels · Wheel to zoom · Middle-drag to pan").arg(canvas_->image().width()).arg(canvas_->image().height()));
    }

    void chooseSize()
    {
        StudioDialog dialog(this);
        dialog.setWindowTitle(tr("Resize Canvas"));
        auto* form = new QFormLayout(&dialog);
        auto* width = new QSpinBox(&dialog);
        auto* height = new QSpinBox(&dialog);
        for (auto* input : {width, height})
            input->setRange(1, maxImageSide);
        width->setValue(canvas_->image().width());
        height->setValue(canvas_->image().height());
        form->addRow(tr("Width"), width);
        form->addRow(tr("Height"), height);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        if (dialog.exec() == QDialog::Accepted)
            canvas_->resizeCanvas({width->value(), height->value()});
    }

    bool save(bool as)
    {
        auto path = source_;
        if (as || !path.endsWith(".png", Qt::CaseInsensitive)) {
            const auto stem = source_.isEmpty() ? QStringLiteral("sprite") : QFileInfo(source_).completeBaseName();
            const QDir folder(source_.isEmpty() ? folder_ : QFileInfo(source_).absolutePath());
            path = QFileDialog::getSaveFileName(this, tr("Save Pixel Art"), folder.filePath(stem + ".png"), tr("PNG image (*.png)"));
            if (path.isEmpty())
                return false;
            if (!path.endsWith(".png", Qt::CaseInsensitive)) {
                path += ".png";
                if (QFileInfo::exists(path) && QMessageBox::question(this, tr("Replace Image"),
                        tr("Replace %1?").arg(QFileInfo(path).fileName()), QMessageBox::Yes | QMessageBox::Cancel,
                        QMessageBox::Cancel) != QMessageBox::Yes)
                    return false;
            }
        } else {
            QImageReader disk(path);
            disk.setAutoTransform(true);
            if (disk.read().convertToFormat(QImage::Format_ARGB32) != savedImage_ &&
                QMessageBox::question(this, tr("Image Changed on Disk"), tr("Replace the changed image with your edits?"),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
                return false;
        }
        QSaveFile file(path);
        if (QFileInfo(path).isSymLink() || !file.open(QIODevice::WriteOnly) ||
            !canvas_->image().save(&file, "PNG") || !file.commit()) {
            QMessageBox::warning(this, tr("Could Not Save Image"), file.errorString());
            return false;
        }
        source_ = path;
        savedImage_ = canvas_->image();
        sync();
        savedCallback_(path);
        return true;
    }

    QString source_, folder_;
    const std::function<void(const QString&)>& savedCallback_;
    Canvas* canvas_;
    QImage savedImage_;
    QPushButton *undo_, *redo_, *cut_, *copy_, *crop_, *colors_[2];
    QLabel *status_, *position_;
};

} // namespace

void editPixelArt(QWidget& parent, const QString& source, const QString& projectFolder,
                  const std::function<void(const QString&)>& saved)
{
    QImage image;
    if (source.isEmpty()) {
        image = QImage(32, 32, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
    } else {
        QImageReader reader(source);
        reader.setAutoTransform(true);
        const auto size = reader.size();
        if (size.width() > maxImageSide || size.height() > maxImageSide) {
            QMessageBox::warning(&parent, QObject::tr("Image Too Large"), QObject::tr("Pixel Art supports canvases up to 4096 × 4096 pixels."));
            return;
        }
        image = reader.read().convertToFormat(QImage::Format_ARGB32);
        if (image.isNull()) {
            QMessageBox::warning(&parent, QObject::tr("Could Not Open Image"), reader.errorString());
            return;
        }
        if (image.width() > maxImageSide || image.height() > maxImageSide) {
            QMessageBox::warning(&parent, QObject::tr("Image Too Large"), QObject::tr("Pixel Art supports canvases up to 4096 × 4096 pixels."));
            return;
        }
    }
    PaintWindow editor(parent, std::move(image), source, projectFolder, saved);
    editor.exec();
}

} // namespace flow::studio
