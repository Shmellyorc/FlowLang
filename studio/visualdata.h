#pragma once

#include "document/data.h"
#include "studio/icons.h"

#include <QHash>
#include <QIcon>
#include <QImage>
#include <QRect>
#include <QWidget>

#include <functional>

class QComboBox;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QSplitter;
class QWheelEvent;
class QToolButton;

namespace flow::studio {

qsizetype visualColumn(const data::Table& table, const QString& name);
const data::Table* frameAtlas(const data::File& file, const data::Table& table, const QString& field);

QToolButton* visualButton(QWidget* parent, Icon glyph, const QString& label, const char* name = nullptr);
QSplitter* visualSplitter(const char* name, QWidget* parent);
void configureThumbnails(QListWidget& list, QSize icon, int width, int textLines);
QLineEdit* frameSearch(const char* name, QWidget* parent);
void filterFramePalette(QListWidget& palette, const QString& query);
int canvasWheelZoom(int percent, const QWheelEvent& event);
QPointF zoomedPan(QPointF pan, QPointF center, QPointF anchor, int from, int to);

struct VisualFrame {
    QImage image;
    QRect source;

    QIcon thumbnail() const;
};

class VisualImages {
public:
    explicit VisualImages(QString folder);
    bool canRead(const QString& asset) const;
    QImage image(const QString& asset);
    VisualFrame frame(const data::Table& atlas, const QStringList& row);
    VisualFrame resolve(const data::Table* atlas, const QString& key);

private:
    QString path(const QString& asset) const;

    QString folder_;
    QHash<QString, QImage> images_;
};

class AtlasCanvas;
class ClipControls;

class AtlasEditor final : public QWidget {
public:
    AtlasEditor(VisualImages& images, const QStringList& assets, QWidget* parent);
    void showTable(const data::Table* table);

    std::function<void(const QString&, const QString&, const QList<QRect>&)> addFrames;

private:
    void loadAsset();
    void updateSelection();
    void importFrames();

    VisualImages& images_;
    const data::Table* table_ = nullptr;
    QString tableName_;
    QComboBox* asset_;
    QCheckBox* skipTransparent_;
    QLineEdit* prefix_;
    QPushButton* add_;
    QLabel* selection_;
    QSpinBox* cellWidth_;
    QSpinBox* cellHeight_;
    QSpinBox* zoom_;
    AtlasCanvas* canvas_;
};

class ClipEditor final : public QWidget {
public:
    ClipEditor(VisualImages& images, QWidget* parent);
    void showTable(const data::Table* table, const data::Table* atlas);

    std::function<void(std::vector<QStringList>, const QString&)> changeRows;

private:
    ClipControls* controls_;
};

} // namespace flow::studio
