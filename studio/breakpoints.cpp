#include "studio/window.h"
#include "studio/dialog.h"
#include "studio/sheet.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace flow::studio {
namespace {

constexpr int documentRole = Qt::UserRole;
constexpr int blockRole = Qt::UserRole + 1;

} // namespace

QWidget* Window::buildBreakpointsPanel()
{
    auto* panel = new QWidget(this);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(8, 6, 8, 6);
    breakpointsTree_ = new QTreeWidget(panel);
    breakpointsTree_->setObjectName("projectBreakpoints");
    breakpointsTree_->setRootIsDecorated(false);
    breakpointsTree_->setAlternatingRowColors(true);
    breakpointsTree_->setHeaderLabels({tr("Source"), tr("Kind"), tr("Condition"), tr("Hit Filter"), tr("Message")});
    breakpointsTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    layout->addWidget(breakpointsTree_, 1);
    auto* commands = new QHBoxLayout;
    auto* edit = new QPushButton(tr("Edit…"), panel);
    auto* remove = new QPushButton(tr("Remove"), panel);
    auto* source = new QPushButton(tr("Go to Source"), panel);
    edit->setObjectName("editBreakpointRule");
    remove->setObjectName("removeBreakpointRule");
    source->setObjectName("openBreakpointSource");
    commands->addWidget(edit);
    commands->addWidget(remove);
    commands->addWidget(source);
    commands->addStretch();
    layout->addLayout(commands);
    const auto selected = [this] {
        const auto* item = breakpointsTree_->currentItem();
        return item ? std::pair(item->data(0, documentRole).toString(), item->data(0, blockRole).toString()) :
            std::pair(QString{}, QString{});
    };
    const auto update = [=, this] {
        const bool enabled = breakpointsTree_->currentItem();
        for (auto* button : {edit, remove, source})
            button->setEnabled(enabled);
    };
    connect(breakpointsTree_, &QTreeWidget::currentItemChanged, panel, update);
    connect(edit, &QPushButton::clicked, this, [=, this] {
        const auto [document, block] = selected();
        if (!document.isEmpty())
            editBreakpoint(document, block);
    });
    const auto navigate = [=, this] {
        const auto [document, block] = selected();
        if (!document.isEmpty())
            showSource(document, block);
    };
    connect(source, &QPushButton::clicked, this, navigate);
    connect(breakpointsTree_, &QTreeWidget::itemActivated, this, navigate);
    connect(remove, &QPushButton::clicked, this, [=, this] {
        const auto [document, block] = selected();
        if (!document.isEmpty() && breakpoints_[document].remove(block))
            breakpointsChanged();
    });
    connect(breakpointsTree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (column != 0)
            return;
        const auto document = item->data(0, documentRole).toString();
        const auto block = item->data(0, blockRole).toString();
        auto rules = breakpoints_.find(document);
        if (rules == breakpoints_.end())
            return;
        auto rule = rules->find(block);
        const bool enabled = item->checkState(0) == Qt::Checked;
        if (rule != rules->end() && rule->enabled != enabled) {
            rule->enabled = enabled;
            breakpointsChanged();
        }
    });
    connect(breakpointsTree_->model(), &QAbstractItemModel::modelReset, panel, update);
    update();
    return panel;
}

void Window::refreshBreakpointsPanel()
{
    if (!breakpointsTree_)
        return;
    const auto* selected = breakpointsTree_->currentItem();
    const auto selectedDocument = selected ? selected->data(0, documentRole).toString() : QString{};
    const auto selectedBlock = selected ? selected->data(0, blockRole).toString() : QString{};
    QHash<QString, QString> filenames;
    if (!breakpoints_.isEmpty()) {
        if (const auto sources = projectSources(nullptr, {}, nullptr, true))
            for (std::size_t i = 0; i < sources->documents.size(); ++i)
                filenames.insert(QString::fromStdString(sources->documents[i].id),
                    QFileInfo(sources->paths.at(qsizetype(i))).fileName());
        for (const auto& test : tests_)
            filenames.insert(test.document, QFileInfo(test.path).fileName());
        for (int i = 0; i < tabs_->count(); ++i)
            if (const auto* sheet = sheetAt(i))
                filenames.insert(QString::fromStdString(sheet->document().id), QFileInfo(sheet->path()).fileName());
    }
    breakpointsTree_->clear();
    QTreeWidgetItem* restore = nullptr;
    {
        const QSignalBlocker blocker(breakpointsTree_);
        for (auto document = breakpoints_.cbegin(); document != breakpoints_.cend(); ++document)
            for (auto block = document->cbegin(); block != document->cend(); ++block) {
                const auto file = filenames.value(document.key(), document.key());
                const auto hitFilter = block->hits ? (block->every ? tr("Every %1 visits") : tr("Visit %1")).arg(block->hits) :
                    tr("Any visit");
                auto* row = new QTreeWidgetItem(breakpointsTree_, {tr("%1 · %2").arg(file, block.key()),
                    block->logpoint ? tr("Logpoint") : tr("Breakpoint"), block->condition, hitFilter, block->message});
                row->setData(0, documentRole, document.key());
                row->setData(0, blockRole, block.key());
                row->setCheckState(0, block->enabled ? Qt::Checked : Qt::Unchecked);
                row->setToolTip(2, block->condition);
                row->setToolTip(4, block->message);
                if (document.key() == selectedDocument && block.key() == selectedBlock)
                    restore = row;
            }
        breakpointsTree_->sortItems(0, Qt::AscendingOrder);
    }
    breakpointsTree_->setCurrentItem(restore ? restore : breakpointsTree_->topLevelItem(0));
}

void Window::syncSheetBreakpoints(Sheet& sheet)
{
    QSet<QString> points, disabled, logs;
    const auto document = breakpoints_.constFind(QString::fromStdString(sheet.document().id));
    if (document != breakpoints_.cend())
        for (auto rule = document->cbegin(); rule != document->cend(); ++rule) {
            points.insert(rule.key());
            if (!rule->enabled)
                disabled.insert(rule.key());
            if (rule->logpoint)
                logs.insert(rule.key());
        }
    sheet.setBreakpoints(std::move(points), std::move(disabled), std::move(logs));
}

void Window::breakpointsChanged()
{
    for (int i = 0; i < tabs_->count(); ++i)
        syncSheetBreakpoints(*sheetAt(i));
    saveDebuggerSettings();
    if (debugging_ && runner_.state() == QProcess::Running)
        runner_.write(QJsonDocument(QJsonObject{{"command", "breakpoints"}, {"points", breakpointPayload()}})
            .toJson(QJsonDocument::Compact) + '\n');
    // An itemChanged handler may still be processing the current row.
    QTimer::singleShot(0, this, &Window::refreshBreakpointsPanel);
}

void Window::editBreakpoint(const QString& document, const QString& block)
{
    if (document.isEmpty() || block.isEmpty())
        return;
    const auto current = breakpoints_.value(document).value(block);
    StudioDialog dialog(this);
    dialog.setObjectName("breakpointRuleDialog");
    dialog.setWindowTitle(tr("Edit Breakpoint or Logpoint"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* enabled = new QCheckBox(tr("Enabled"), &dialog);
    enabled->setObjectName("breakpointEnabled");
    enabled->setChecked(current.enabled);
    form->addRow(enabled);
    auto* kind = new QComboBox(&dialog);
    kind->setObjectName("breakpointKind");
    kind->addItems({tr("Pause execution"), tr("Log a message")});
    kind->setCurrentIndex(current.logpoint ? 1 : 0);
    form->addRow(tr("When matched"), kind);
    auto* condition = new QLineEdit(current.condition, &dialog);
    condition->setObjectName("breakpointCondition");
    condition->setPlaceholderText(tr("For example, health <= 20"));
    form->addRow(tr("Condition"), condition);
    auto* filter = new QComboBox(&dialog);
    filter->setObjectName("breakpointFilter");
    filter->addItems({tr("Any visit"), tr("Visit number"), tr("Every N visits")});
    filter->setCurrentIndex(current.hits ? current.every ? 2 : 1 : 0);
    form->addRow(tr("Hit filter"), filter);
    auto* hits = new QSpinBox(&dialog);
    hits->setObjectName("breakpointHits");
    hits->setRange(1, 1000000000);
    hits->setValue(current.hits ? current.hits : 1);
    hits->setEnabled(filter->currentIndex() != 0);
    connect(filter, &QComboBox::currentIndexChanged, &dialog, [hits](int index) { hits->setEnabled(index != 0); });
    form->addRow(tr("Visit count"), hits);
    auto* message = new QLineEdit(current.message, &dialog);
    message->setObjectName("breakpointMessage");
    message->setPlaceholderText(tr(R"($"Room: {lastRoom}, health: {health}")"));
    message->setEnabled(kind->currentIndex() == 1);
    connect(kind, &QComboBox::currentIndexChanged, &dialog, [message](int index) { message->setEnabled(index == 1); });
    form->addRow(tr("Log message"), message);
    layout->addLayout(form);
    auto* help = new QLabel(tr("Conditions and log expressions read values in scope before the block runs. The hit filter counts visits before the condition is checked."), &dialog);
    help->setWordWrap(true);
    layout->addWidget(help);
    auto* error = new QLabel(&dialog);
    error->setWordWrap(true);
    layout->addWidget(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const bool logpoint = kind->currentIndex() == 1;
        const auto expression = condition->text().trimmed();
        const auto log = message->text();
        if (!expression.isEmpty())
            if (const auto parsed = execution::DebugExpression::parse(expression); !parsed) {
                error->setText(parsed.error());
                return;
            }
        if (logpoint) {
            if (log.trimmed().isEmpty()) {
                error->setText(tr("Enter a log message."));
                return;
            }
            if (log.startsWith("$\""))
                if (const auto parsed = execution::DebugExpression::parse(log); !parsed) {
                    error->setText(parsed.error());
                    return;
                }
        }
        breakpoints_[document].insert(block, {enabled->isChecked(), logpoint, expression,
            logpoint ? log : QString{}, filter->currentIndex() ? hits->value() : 0, filter->currentIndex() == 2});
        dialog.accept();
    });
    dialog.resize(590, dialog.sizeHint().height());
    if (dialog.exec() == QDialog::Accepted)
        breakpointsChanged();
}

} // namespace flow::studio
