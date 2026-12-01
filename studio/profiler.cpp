#include "studio/profiler.h"

#include <QAbstractScrollArea>
#include <QEvent>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace flow::studio {
namespace {

constexpr auto numericalRole = Qt::UserRole + 2;
constexpr int rowHeight = 25;

QString milliseconds(qint64 ns)
{
    return QString::number(ns / 1000000.0, 'f', 3);
}

class TimingRow final : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;

    bool operator<(const QTreeWidgetItem& other) const override
    {
        const int column = treeWidget()->sortColumn();
        return column == 0 ? QTreeWidgetItem::operator<(other) :
            data(column, numericalRole).toLongLong() < other.data(column, numericalRole).toLongLong();
    }
};

QColor heat(double share)
{
    const QColor blue("#7db6f3"), yellow("#f7d474"), red("#f28180");
    const bool high = share > 0.05;
    const auto from = high ? yellow : blue;
    const auto to = high ? red : yellow;
    const double mix = std::clamp(high ? (share - 0.05) / 0.15 : share / 0.05, 0.0, 1.0);
    return QColor::fromRgbF(std::lerp(from.redF(), to.redF(), mix), std::lerp(from.greenF(), to.greenF(), mix),
        std::lerp(from.blueF(), to.blueF(), mix));
}

} // namespace

class FlameGraph final : public QAbstractScrollArea {
public:
    explicit FlameGraph(QWidget* parent) : QAbstractScrollArea(parent)
    {
        setObjectName("flameGraph");
        setAccessibleName(tr("Timing flame graph"));
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        connect(verticalScrollBar(), &QScrollBar::valueChanged, viewport(), qOverload<>(&QWidget::update));
    }

    void setProfile(const QJsonArray& rows, qint64 duration)
    {
        nodes_.clear();
        duration_ = qMax<qint64>(1, duration);
        for (const auto& item : rows) {
            const auto row = item.toObject();
            const int parent = row["parent"].toInt(-1);
            const auto index = static_cast<int>(nodes_.size());
            if ((index == 0 && parent != -1) || (index > 0 && (parent < 0 || parent >= index)))
                break;
            nodes_.push_back({row["name"].toString(), row["calls"].toInteger(), row["total"].toInteger(),
                row["self"].toInteger(), row["document"].toString(), row["block"].toString(), parent, {}});
            if (parent >= 0)
                nodes_[parent].children.push_back(index);
        }
        setProperty("recordedPaths", static_cast<int>(nodes_.size()));
        resetZoom();
    }

    void setFilter(QString filter)
    {
        filter_ = std::move(filter);
        viewport()->update();
    }

    void resetZoom()
    {
        zoom_ = nodes_.empty() ? -1 : 0;
        verticalScrollBar()->setValue(0);
        updateGraph();
    }

    void navigate(const ProfilerPanel::Navigate& navigate) const
    {
        for (int at = zoom_; at >= 0; at = nodes_[at].parent) {
            const auto& node = nodes_[at];
            if (!node.document.isEmpty()) {
                navigate(node.document, node.block);
                return;
            }
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QAbstractScrollArea::resizeEvent(event);
        updateGraph();
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(viewport());
        painter.fillRect(viewport()->rect(), palette().color(QPalette::Base));
        if (zoom_ < 0) {
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(viewport()->rect(), Qt::AlignCenter, tr("Run the profiler to record call paths."));
            return;
        }
        painter.translate(0, -verticalScrollBar()->value());
        const auto metrics = painter.fontMetrics();
        for (const auto& box : boxes_) {
            const auto& node = nodes_[box.index];
            if (!box.rect.translated(0, -verticalScrollBar()->value()).intersects(viewport()->rect()))
                continue;
            auto fill = heat(node.self / double(duration_));
            if (!node.name.contains(filter_, Qt::CaseInsensitive))
                fill.setAlpha(90);
            painter.fillRect(box.rect.adjusted(0, 0, -1, -1), fill);
            if (box.rect.width() >= 24) {
                painter.setPen(QColor("#172131"));
                painter.drawText(box.rect.adjusted(5, 0, -4, -1), Qt::AlignVCenter,
                    metrics.elidedText(node.name, Qt::ElideRight, qFloor(box.rect.width()) - 9));
            }
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton) {
            if (const int index = hit(event->position()); index >= 0) {
                zoom_ = index;
                verticalScrollBar()->setValue(0);
                updateGraph();
            }
        }
    }

    bool viewportEvent(QEvent* event) override
    {
        if (event->type() == QEvent::ToolTip) {
            const auto* help = static_cast<QHelpEvent*>(event);
            if (const int index = hit(help->pos()); index >= 0) {
                const auto& node = nodes_[index];
                QToolTip::showText(help->globalPos(), tr("%1\nCalls  %2\nTotal  %3 ms\nSelf  %4 ms (%5% of run)")
                    .arg(node.name).arg(node.calls).arg(milliseconds(node.total), milliseconds(node.self),
                    QString::number(node.self * 100.0 / duration_, 'f', 1)), viewport());
            } else {
                QToolTip::hideText();
            }
            return true;
        }
        return QAbstractScrollArea::viewportEvent(event);
    }

private:
    struct Node {
        QString name;
        qint64 calls;
        qint64 total;
        qint64 self;
        QString document;
        QString block;
        int parent;
        std::vector<int> children;
    };
    struct Box {
        QRectF rect;
        int index;
    };

    int hit(QPointF point) const
    {
        point.ry() += verticalScrollBar()->value();
        const auto found = std::ranges::find_if(boxes_, [point](const Box& box) { return box.rect.contains(point); });
        return found == boxes_.end() ? -1 : found->index;
    }

    void updateGraph()
    {
        boxes_.clear();
        int height = 0;
        if (zoom_ >= 0) {
            const auto layout = [&](const auto& self, int index, double x, double width, int depth) -> void {
                const auto& node = nodes_[index];
                if (width < 1)
                    return;
                height = qMax(height, (depth + 1) * rowHeight);
                boxes_.push_back({QRectF(x, depth * rowHeight, width, rowHeight), index});
                if (node.total <= 0)
                    return;
                double left = x;
                for (const auto child : node.children) {
                    const double space = width * nodes_[child].total / node.total;
                    self(self, child, left, space, depth + 1);
                    left += space;
                }
            };
            layout(layout, zoom_, 0, viewport()->width(), 0);
        }
        verticalScrollBar()->setPageStep(viewport()->height());
        verticalScrollBar()->setRange(0, qMax(0, height - viewport()->height()));
        viewport()->update();
    }

    std::vector<Node> nodes_;
    std::vector<Box> boxes_;
    QString filter_;
    qint64 duration_ = 1;
    int zoom_ = -1;
};

ProfilerPanel::ProfilerPanel(Navigate navigate, QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    summary_ = new QLabel(this);
    layout->addWidget(summary_);
    auto* tabs = new QTabWidget(this);
    layout->addWidget(tabs);
    auto* chart = new QWidget(tabs);
    auto* chartLayout = new QVBoxLayout(chart);
    auto* controls = new QHBoxLayout;
    filter_ = new QLineEdit(chart);
    filter_->setPlaceholderText(tr("Highlight routines"));
    filter_->setClearButtonEnabled(true);
    controls->addWidget(filter_, 1);
    auto* reset = new QPushButton(tr("Reset Zoom"), chart);
    auto* source = new QPushButton(tr("Go to Source"), chart);
    controls->addWidget(reset);
    controls->addWidget(source);
    chartLayout->addLayout(controls);
    auto* legend = new QLabel(tr("Self time share  ·  Blue 0%   Yellow 5%   Red 20% or more"), chart);
    legend->setWordWrap(true);
    chartLayout->addWidget(legend);
    graph_ = new FlameGraph(chart);
    chartLayout->addWidget(graph_, 1);
    tabs->addTab(chart, tr("Flame Graph"));
    connect(reset, &QPushButton::clicked, graph_, &FlameGraph::resetZoom);
    connect(filter_, &QLineEdit::textChanged, graph_, &FlameGraph::setFilter);
    connect(source, &QPushButton::clicked, graph_, [this, navigate] { graph_->navigate(navigate); });

    hotspots_ = new QTreeWidget(tabs);
    hotspots_->setObjectName("profileResults");
    hotspots_->setHeaderLabels({tr("Routine"), tr("Calls"), tr("Total (ms)"), tr("Self (ms)")});
    hotspots_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1; column < hotspots_->columnCount(); ++column)
        hotspots_->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    hotspots_->setRootIsDecorated(false);
    hotspots_->setSortingEnabled(true);
    hotspots_->sortByColumn(3, Qt::DescendingOrder);
    tabs->addTab(hotspots_, tr("Hotspots"));
    connect(hotspots_, &QTreeWidget::itemActivated, this, [navigate](QTreeWidgetItem* item) {
        navigate(item->data(0, Qt::UserRole).toString(), item->data(0, Qt::UserRole + 1).toString());
    });
    clear();
}

void ProfilerPanel::clear()
{
    summary_->setText(tr("No recording"));
    graph_->setProfile({}, 0);
    hotspots_->clear();
}

void ProfilerPanel::setProfile(const QJsonObject& profile)
{
    const auto duration = profile["duration"].toInteger();
    summary_->setText(tr("Recorded %1 ms of elapsed time").arg(milliseconds(duration)) +
        (profile["truncated"].toBool() ? tr(" · Call graph reached its recording limit") : QString{}));
    graph_->setProfile(profile["paths"].toArray(), duration);
    const bool sorting = hotspots_->isSortingEnabled();
    hotspots_->setSortingEnabled(false);
    hotspots_->clear();
    for (const auto& value : profile["rows"].toArray()) {
        const auto timing = value.toObject();
        const auto calls = timing["calls"].toInteger();
        const auto total = timing["total"].toInteger();
        const auto self = timing["self"].toInteger();
        auto* row = new TimingRow(hotspots_, {timing["name"].toString(), QString::number(calls),
            milliseconds(total), milliseconds(self)});
        row->setData(0, Qt::UserRole, timing["document"].toString());
        row->setData(0, Qt::UserRole + 1, timing["block"].toString());
        row->setData(1, numericalRole, calls);
        row->setData(2, numericalRole, total);
        row->setData(3, numericalRole, self);
    }
    hotspots_->setSortingEnabled(sorting);
}

} // namespace flow::studio
