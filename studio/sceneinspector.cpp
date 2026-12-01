#include "studio/window.h"
#include "document/data.h"

#include <QCheckBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QJsonDocument>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace flow::studio {
namespace {
enum RowRole { InstanceRole = Qt::UserRole, DocumentRole, BlockRole, DefinitionRole };
}

QWidget* Window::buildSceneInspector()
{
    auto* panel = new QWidget(this);
    auto* layout = new QVBoxLayout(panel);
    auto* controls = new QHBoxLayout;
    sceneInspectionStatus_ = new QLabel(tr("Run a scene to inspect it."), panel);
    controls->addWidget(sceneInspectionStatus_, 1);
    for (const auto& [id, title] : {
             std::pair{QStringLiteral("collision"), tr("Collision bounds")},
             std::pair{QStringLiteral("triggers"), tr("Trigger zones")},
             std::pair{QStringLiteral("camera"), tr("Camera viewport")}}) {
        auto* toggle = new QCheckBox(title, panel);
        toggle->setObjectName("sceneOverlay-" + id);
        toggle->setToolTip(tr("Show this overlay in scenes that support it."));
        sceneOverlays_.insert(id, toggle);
        controls->addWidget(toggle);
        connect(toggle, &QCheckBox::toggled, this, &Window::sendSceneOverlays);
    }
    auto* open = new QPushButton(tr("Go to Source"), panel);
    open->setEnabled(false);
    controls->addWidget(open);
    layout->addLayout(controls);
    sceneInspectionTree_ = new QTreeWidget(panel);
    sceneInspectionTree_->setObjectName("sceneInspectionTree");
    sceneInspectionTree_->setHeaderLabels({tr("Scene or actor"), tr("State"), tr("Definition"), tr("Values")});
    for (int i = 0; i < 3; ++i)
        sceneInspectionTree_->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    sceneInspectionTree_->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    layout->addWidget(sceneInspectionTree_, 1);
    connect(sceneInspectionTree_, &QTreeWidget::currentItemChanged, open, [open](auto* row) { open->setEnabled(row); });
    connect(sceneInspectionTree_, &QTreeWidget::itemActivated, this, &Window::openInspectedActor);
    connect(open, &QPushButton::clicked, this, &Window::openInspectedActor);
    return panel;
}

void Window::sendSceneOverlays()
{
    if (runner_.state() != QProcess::Running || activeTest_)
        return;
    for (auto i = sceneOverlays_.cbegin(); i != sceneOverlays_.cend(); ++i)
        runner_.write(QJsonDocument(QJsonObject{{"command", "sceneOverlay"}, {"name", i.key()},
            {"visible", i.value()->isChecked()}}).toJson(QJsonDocument::Compact) + '\n');
}

void Window::showSceneInspection(const QJsonObject& event)
{
    const auto scenes = event["scenes"].toArray();
    const auto* current = sceneInspectionTree_->currentItem();
    const auto selected = current ? current->data(0, InstanceRole).toString() : QString{};
    QHash<QString, QTreeWidgetItem*> existing;
    for (QTreeWidgetItemIterator i(sceneInspectionTree_); *i; ++i)
        existing.insert((*i)->data(0, InstanceRole).toString(), *i);
    QSet<QString> seen;
    const auto rowFor = [&](const QString& id, QTreeWidgetItem* scene) {
        seen.insert(id);
        if (auto* row = existing.value(id))
            return row;
        auto* row = scene ? new QTreeWidgetItem(scene) : new QTreeWidgetItem(sceneInspectionTree_);
        row->setData(0, InstanceRole, id);
        return row;
    };
    for (qsizetype index = scenes.size(); index > 0; --index) {
        const auto scene = scenes[index - 1].toObject();
        const auto id = scene["instance"].toString();
        auto* parent = rowFor(id, nullptr);
        const bool expanded = parent->childCount() ? parent->isExpanded() : true;
        parent->setText(0, scene["name"].toString());
        parent->setText(1, index == scenes.size() ? scene["phase"].toString() : tr("Suspended"));
        parent->setData(0, DocumentRole, scene["document"].toString());
        parent->setData(0, BlockRole, scene["block"].toString());
        for (const auto& actorValue : scene["actors"].toArray()) {
            const auto actor = actorValue.toObject();
            const auto name = actor["id"].toString();
            auto* row = rowFor(id + '/' + name, parent);
            row->setText(0, name);
            row->setText(2, actor["definition"].toString());
            row->setText(3, actor["values"].toString());
            row->setData(0, DefinitionRole, actor["definition"].toString());
            row->setData(0, DocumentRole, scene["document"].toString());
            row->setData(0, BlockRole, scene["block"].toString());
        }
        parent->setExpanded(expanded);
    }
    for (int i = sceneInspectionTree_->topLevelItemCount() - 1; i >= 0; --i) {
        auto* scene = sceneInspectionTree_->topLevelItem(i);
        if (!seen.contains(scene->data(0, InstanceRole).toString())) {
            delete scene;
            continue;
        }
        for (int child = scene->childCount() - 1; child >= 0; --child)
            if (!seen.contains(scene->child(child)->data(0, InstanceRole).toString()))
                delete scene->child(child);
    }
    if (sceneInspectionTree_->currentItem() && sceneInspectionTree_->currentItem()->data(0, InstanceRole) != selected)
        sceneInspectionTree_->setCurrentItem(nullptr);
    sceneInspectionStatus_->setText(event["paused"].toBool() ? tr("Paused") :
        scenes.isEmpty() ? tr("No active scene.") : tr("Live scene state"));
}

void Window::openInspectedActor()
{
    const auto* row = sceneInspectionTree_->currentItem();
    if (!row)
        return;
    const auto path = row->data(0, DefinitionRole).toString().split('/');
    if (!debugging_ && path.size() == 3) {
        for (const auto& entry : project_.dataFiles) {
            const auto filename = sheetPath(entry);
            const auto file = data::read(filename);
            if (!file || file->name != path[0])
                continue;
            const auto table = std::ranges::find(file->tables, path[1], &data::Table::name);
            if (table == file->tables.end())
                break;
            const auto column = std::ranges::find(table->columns, table->key, &data::Column::name);
            if (column == table->columns.end())
                break;
            const auto key = qsizetype(column - table->columns.begin());
            const auto item = std::ranges::find_if(table->rows, [&](const auto& values) { return values.value(key) == path[2]; });
            if (item != table->rows.end()) {
                openData(filename, table->name, int(item - table->rows.begin()));
                return;
            }
            break;
        }
    }
    showSource(row->data(0, DocumentRole).toString(), row->data(0, BlockRole).toString());
}

} // namespace flow::studio
