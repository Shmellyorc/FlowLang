#include "studio/debugger.h"

#include "execution/debugexpression.h"

#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QToolButton>
#include <QVBoxLayout>


namespace flow::studio {
using namespace execution;
namespace {

void styleTree(QTreeWidget& tree, const QString& name, const QStringList& headings)
{
    tree.setObjectName(name);
    tree.setHeaderLabels(headings);
    tree.setAlternatingRowColors(true);
    tree.header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree.header()->setStretchLastSection(true);
    tree.setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree.setUniformRowHeights(true);
}

} // namespace

DebuggerPanel::DebuggerPanel(QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    state_ = new QLabel(tr("Start Debug to inspect the program."), this);
    state_->setObjectName("debugState");
    controls_ = new QHBoxLayout;
    controls_->addWidget(state_);
    controls_->addStretch();
    layout->addLayout(controls_);

    auto* views = new QSplitter(Qt::Horizontal, this);
    layout->addWidget(views);
    const auto area = [&](const QString& label) {
        auto* widget = new QWidget(views);
        auto* column = new QVBoxLayout(widget);
        column->setContentsMargins(2, 0, 2, 0);
        auto* heading = new QLabel(label, widget);
        auto font = heading->font();
        font.setBold(true);
        heading->setFont(font);
        column->addWidget(heading);
        return column;
    };
    auto* frames = area(tr("Call Stack"));
    stack_ = new QTreeWidget(views);
    styleTree(*stack_, "debugCallStack", {tr("Frame"), tr("Source")});
    stack_->setRootIsDecorated(false);
    frames->addWidget(stack_);
    auto* variables = area(tr("Locals and Globals"));
    locals_ = new QTreeWidget(views);
    styleTree(*locals_, "debugLocals", {tr("Name"), tr("Value"), tr("Type")});
    variables->addWidget(locals_);
    watchPanel_ = new QWidget(this);
    auto* watches = new QVBoxLayout(watchPanel_);
    watches->setContentsMargins(7, 5, 7, 5);
    watchTree_ = new QTreeWidget(watchPanel_);
    styleTree(*watchTree_, "debugWatches", {tr("Expression"), tr("Value"), tr("Type")});
    watchTree_->setRootIsDecorated(false);
    watchTree_->header()->setStretchLastSection(false);
    watchTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    watchTree_->header()->resizeSection(1, 136);
    watchTree_->header()->resizeSection(2, 83);
    watches->addWidget(watchTree_);
    auto* edits = new QHBoxLayout;
    watchInput_ = new QLineEdit(watchPanel_);
    watchInput_->setObjectName("debugWatchInput");
    watchInput_->setPlaceholderText(tr("Expression"));
    auto* add = new QPushButton(tr("Add"), watchPanel_);
    add->setObjectName("addDebugWatch");
    auto* remove = new QPushButton(tr("Remove"), watchPanel_);
    edits->addWidget(watchInput_, 1);
    edits->addWidget(add);
    edits->addWidget(remove);
    watches->addLayout(edits);
    views->setSizes({230, 490});

    connect(stack_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        selectFrame(item ? stack_->indexOfTopLevelItem(item) : -1);
    });
    connect(stack_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        selectFrame(stack_->indexOfTopLevelItem(item));
    });
    const auto addWatch = [this] {
        const auto expression = watchInput_->text().trimmed();
        if (expression.isEmpty())
            return;
        if (const auto duplicate = watches_.indexOf(expression); duplicate >= 0 && duplicate != editingWatch_)
            return;
        if (editingWatch_ >= 0 && editingWatch_ < watches_.size())
            watches_[editingWatch_] = expression;
        else
            watches_.push_back(expression);
        editingWatch_ = -1;
        watchInput_->setPlaceholderText(tr("Expression"));
        watchInput_->clear();
        updateWatches();
        emit watchesChanged();
    };
    connect(watchInput_, &QLineEdit::returnPressed, this, addWatch);
    connect(add, &QPushButton::clicked, this, addWatch);
    connect(remove, &QPushButton::clicked, this, [this] {
        const auto row = watchTree_->indexOfTopLevelItem(watchTree_->currentItem());
        if (row >= 0) {
            watches_.removeAt(row);
            if (row == editingWatch_)
                editingWatch_ = -1;
            else if (row < editingWatch_)
                --editingWatch_;
            updateWatches();
            emit watchesChanged();
        }
    });
    connect(watchTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        editingWatch_ = watchTree_->indexOfTopLevelItem(item);
        watchInput_->setPlaceholderText(tr("Edit watch expression"));
        watchInput_->setText(item->text(0));
        watchInput_->setFocus();
        watchInput_->selectAll();
    });
}

void DebuggerPanel::setControls(const QList<QAction*>& actions)
{
    for (auto* action : actions) {
        auto* button = new QToolButton(this);
        button->setDefaultAction(action);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        controls_->addWidget(button);
    }
}

void DebuggerPanel::setWatches(QStringList watches)
{
    watches_ = std::move(watches);
    editingWatch_ = -1;
    watchInput_->clear();
    updateWatches();
}

void DebuggerPanel::setFrames(const QJsonArray& frames, const QHash<QString, QString>& filenames, bool navigate)
{
    frames_ = frames;
    QJsonObject scene;
    {
        const QSignalBlocker blocker(stack_);
        stack_->clear();
        for (const auto& frame : frames_) {
            const auto data = frame.toObject();
            if (scene.isEmpty() && data.contains("scene"))
                scene = data;
            auto name = data["name"].toString();
            if (data["sceneSuspended"].toBool())
                name += tr(" · Suspended");
            else if (data.contains("scene"))
                name += tr(" · Active");
            new QTreeWidgetItem(stack_, {name, filenames.value(data["document"].toString())});
        }
    }
    auto status = scene.isEmpty() ? tr("Paused before the highlighted block") :
        tr("Scene %1 · %2").arg(scene["scene"].toString(), scene["scenePhase"].toString());
    if (scene["sceneStopping"].toBool())
        status += tr(" · Stopping scenes");
    else if (scene["scenePopping"].toBool())
        status += tr(" · Popping scene");
    else if (const auto target = scene["pendingScene"].toString(); !target.isEmpty())
        status += (scene["scenePushing"].toBool() ? tr(" · Push scene: %1") : tr(" · Next scene: %1")).arg(target);
    state_->setText(status);
    if (stack_->topLevelItemCount()) {
        const QSignalBlocker blocker(stack_);
        stack_->setCurrentItem(stack_->topLevelItem(0));
        selectFrame(0, navigate);
    }
}

void DebuggerPanel::clearFrames(const QString& status)
{
    frames_ = {};
    stack_->clear();
    selectFrame(-1);
    state_->setText(status);
}

void DebuggerPanel::selectFrame(int row, bool navigate)
{
    locals_->clear();
    variables_ = {};
    if (row >= 0 && row < frames_.size()) {
        const auto frame = frames_[row].toObject();
        variables_ = frame["variables"].toArray();
        const auto arguments = frame["sceneArguments"].toArray();
        if (!arguments.isEmpty()) {
            auto* group = new QTreeWidgetItem(locals_, {tr("Scene Entry Arguments")});
            group->setExpanded(true);
            for (const auto& argument : arguments) {
                const auto value = argument.toObject();
                const auto display = displayed(fromVariable(value));
                auto* item = new QTreeWidgetItem(group, {value["name"].toString(), display, value["type"].toString()});
                item->setToolTip(1, display);
            }
        }
        QTreeWidgetItem* globals = nullptr;
        QTreeWidgetItem* locals = nullptr;
        QHash<QString, QTreeWidgetItem*> bindings;
        for (const auto& item : variables_) {
            const auto variable = item.toObject();
            auto*& group = variable["global"].toBool() ? globals : locals;
            if (!group) {
                group = new QTreeWidgetItem(locals_, {variable["global"].toBool() ? tr("Globals") : tr("Locals")});
                group->setExpanded(true);
            }
            const auto name = variable["name"].toString();
            const auto separator = name.lastIndexOf('.');
            auto* parent = separator >= 0 ? bindings.value(name.left(separator), group) : group;
            const auto value = displayed(fromVariable(variable));
            auto* binding = new QTreeWidgetItem(parent, {name.mid(separator + 1), value, variable["type"].toString()});
            binding->setToolTip(1, value);
            bindings.insert(name, binding);
        }
        if (navigate)
            emit frameSelected(frame["document"].toString(), frame["block"].toString());
    }
    updateWatches();
}

void DebuggerPanel::updateWatches()
{
    const auto selected = watchTree_->indexOfTopLevelItem(watchTree_->currentItem());
    watchTree_->clear();
    QHash<QString, WatchValue> bindings;
    for (const auto& item : variables_) {
        const auto variable = item.toObject();
        const auto name = variable["name"].toString();
        setWatchBinding(bindings, name, fromVariable(variable));
    }
    for (const auto& expression : watches_) {
        QString value;
        QString type;
        if (stack_->currentItem()) {
            const auto syntax = DebugExpression::parse(expression);
            if (!syntax) {
                value = syntax.error();
            } else if (const auto result = syntax->evaluate(bindings)) {
                value = displayed(*result);
                type = result->kind;
            } else {
                value = result.error();
            }
        }
        auto* row = new QTreeWidgetItem(watchTree_, {expression, value, type});
        row->setToolTip(1, value);
    }
    if (selected >= 0)
        watchTree_->setCurrentItem(watchTree_->topLevelItem(selected));
}

} // namespace flow::studio
