#include "studio/window.h"

#include "studio/icons.h"
#include "studio/sheet.h"

#include <QAction>
#include <QDockWidget>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMenu>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSettings>
#include <QSplitter>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace flow::studio {

QWidget* Window::buildTestExplorer()
{
    auto* panel = new QWidget(this);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(6, 5, 6, 5);
    auto* toolbar = new QHBoxLayout;
    const auto add = [this, panel, toolbar](const QString& label, const char* id, Icon glyph, auto callback) {
        auto* action = new QAction(icon(glyph), label, this);
        action->setObjectName(id);
        connect(action, &QAction::triggered, this, callback);
        auto* button = new QToolButton(panel);
        button->setDefaultAction(action);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toolbar->addWidget(button);
        return action;
    };
    runAllTests_ = add(tr("Run All"), "runAllTests", Icon::Run, [this] { runTests(true); });
    runSelectedTest_ = add(tr("Run Test"), "runSelectedTest", Icon::Run, [this] { runTests(false); });
    debugSelectedTest_ = add(tr("Debug Test"), "debugSelectedTest", Icon::Inspect, [this] { runTests(false, true); });
    openTestSource_ = add(tr("Go to Source"), "openTestSource", Icon::File, [this] {
        const int row = testTree_->indexOfTopLevelItem(testTree_->currentItem());
        if (row < 0)
            return;
        const auto& test = tests_.at(row);
        const auto result = testResults_.value({test.document, test.block});
        const auto document = result.failure["document"].toString();
        const auto block = result.failure["block"].toString();
        if (!document.isEmpty() && !block.isEmpty()) {
            showSource(document, block);
        } else {
            openSheet(test.path);
            if (auto* sheet = openTab(test.path))
                sheet->selectBlock(test.block.toStdString());
        }
    });
    toolbar->addStretch();
    layout->addLayout(toolbar);
    auto* split = new QSplitter(Qt::Horizontal, panel);
    testTree_ = new QTreeWidget(split);
    testTree_->setObjectName("testResults");
    testTree_->setRootIsDecorated(false);
    testTree_->setUniformRowHeights(true);
    testTree_->setHeaderLabels({tr("Test"), tr("Sheet"), tr("Status"), tr("Duration")});
    testTree_->header()->setStretchLastSection(false);
    testTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1; column < 4; ++column)
        testTree_->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    testDetails_ = new QPlainTextEdit(split);
    testDetails_->setObjectName("testDetails");
    testDetails_->setReadOnly(true);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    layout->addWidget(split, 1);
    connect(testTree_, &QTreeWidget::currentItemChanged, this, [this] {
        updateTestDetails();
        updateTestActions();
    });
    connect(testTree_, &QTreeWidget::itemActivated, openTestSource_, &QAction::trigger);
    testTimeout_.setSingleShot(true);
    connect(&testTimeout_, &QTimer::timeout, this, [this] {
        if (!activeTest_ || runner_.state() == QProcess::NotRunning)
            return;
        testStopReason_ = tr("Timed out after %1 seconds.").arg(testTimeout_.interval() / 1000);
        runner_.kill();
    });
    return panel;
}

void Window::setupTestMenu(QMenu& menu)
{
    menu.addActions({runAllTests_, runSelectedTest_, debugSelectedTest_});
    menu.addSeparator();
    menu.addAction(testDock_->toggleViewAction());
}

void Window::refreshTests()
{
    if (!testTree_ || testSources_)
        return;
    const auto* current = testTree_->currentItem();
    const auto selection = current ? current->data(0, Qt::UserRole).toStringList() : QStringList{};
    QStringList errors;
    storage::Sources sources;
    for (const auto& entry : project_.sheets) {
        if (projectPath_.isEmpty() || sheetKind(entry) != SheetKind::Tests)
            continue;
        const auto path = sheetPath(entry);
        const auto* sheet = openTab(path);
        auto loaded = sheet ? std::expected<Document, QString>(sheet->document()) : storage::readDocument(path);
        if (!loaded) {
            errors.push_back(tr("%1 — %2").arg(QFileInfo(path).fileName(), loaded.error()));
            continue;
        }
        sources.documents.push_back(std::move(*loaded));
        sources.paths.push_back(path);
    }
    tests_ = testing::discover(sources);
    QSignalBlocker block(testTree_);
    testTree_->clear();
    for (const auto& test : tests_) {
        const auto result = testResults_.value({test.document, test.block});
        auto* row = new QTreeWidgetItem(testTree_, {test.name, QFileInfo(test.path).fileName(),
            result.status.isEmpty() ? tr("Not Run") : result.status, result.duration});
        const QStringList key{test.document, test.block};
        row->setData(0, Qt::UserRole, key);
        if (key == selection)
            testTree_->setCurrentItem(row);
    }
    if (!testTree_->currentItem() && testTree_->topLevelItemCount())
        testTree_->setCurrentItem(testTree_->topLevelItem(0));
    updateTestDetails();
    if (!errors.isEmpty())
        testDetails_->appendPlainText(errors.join(u'\n'));
    updateTestActions();
}

void Window::updateTestActions()
{
    if (!runAllTests_)
        return;
    const bool idle = !testSources_ && runner_.state() == QProcess::NotRunning && !publishingBatch_;
    const bool selected = testTree_->currentItem();
    runAllTests_->setEnabled(idle && !tests_.empty());
    runSelectedTest_->setEnabled(idle && selected);
    debugSelectedTest_->setEnabled(idle && selected);
    openTestSource_->setEnabled(selected);
}

void Window::updateTestDetails()
{
    const int row = testTree_->indexOfTopLevelItem(testTree_->currentItem());
    if (row < 0) {
        testDetails_->setPlainText(projectPath_.isEmpty() ? tr("Open a project to see its tests.") :
            tr("Create a Test Sheet from the Project menu, then add a named Test block."));
        return;
    }
    const auto& test = tests_.at(row);
    const auto result = testResults_.value({test.document, test.block});
    QString detail;
    if (!result.failure.isEmpty()) {
        const auto code = result.failure["code"].toString();
        detail = code.isEmpty() ? result.failure["message"].toString() :
            tr("%1  %2").arg(code, result.failure["message"].toString());
        detail += u'\n';
        if (result.failure.contains("expected")) {
            detail += tr("Expected %1").arg(result.failure["expected"].toString()) + u'\n';
            detail += tr("Actual %1").arg(result.failure["actual"].toString()) + u'\n';
        }
    }
    if (!result.log.isEmpty())
        detail += result.log;
    testDetails_->setPlainText(detail.isEmpty() ? result.status : detail.trimmed());
}

void Window::runTests(bool all, bool debugging)
{
    if (testSources_ || runner_.state() != QProcess::NotRunning || publishingBatch_)
        return;
    testDock_->show();
    testDock_->raise();
    commitProperties();
    refreshTests();
    const int row = testTree_->indexOfTopLevelItem(testTree_->currentItem());
    if (tests_.empty() || (!all && row < 0))
        return;
    auto sources = projectSources(nullptr, {}, nullptr, true);
    if (!sources) {
        testDetails_->setPlainText(sources.error());
        showStatus(tr("Could not load project tests."));
        return;
    }
    testSources_ = std::move(*sources);
    pendingTests_ = all ? tests_ : std::vector{tests_.at(row)};
    for (const auto& test : pendingTests_)
        testResults_.remove({test.document, test.block});
    if (all)
        for (int i = 0; i < testTree_->topLevelItemCount(); ++i) {
            auto* item = testTree_->topLevelItem(i);
            item->setText(2, tr("Queued"));
            item->setText(3, {});
        }
    std::ranges::reverse(pendingTests_);
    debugTest_ = debugging;
    advanceTests();
}

void Window::advanceTests()
{
    if (pendingTests_.empty()) {
        testSources_.reset();
        refreshTests();
        updateActions();
        return;
    }
    activeTest_ = std::move(pendingTests_.back());
    pendingTests_.pop_back();
    testStopReason_.clear();
    testResults_[{activeTest_->document, activeTest_->block}] = {tr("Running…"), {}, {}, {}};
    for (int i = 0; i < testTree_->topLevelItemCount(); ++i) {
        auto* row = testTree_->topLevelItem(i);
        if (row->data(0, Qt::UserRole).toStringList() == QStringList{activeTest_->document, activeTest_->block}) {
            row->setText(2, tr("Running…"));
            row->setText(3, {});
            break;
        }
    }
    updateTestDetails();
    testScratch_ = std::make_unique<QTemporaryDir>();
    testElapsed_.start();
    if (!testScratch_->isValid()) {
        pendingTests_.clear();
        finishTest(false, tr("Could not create an isolated test folder."));
        return;
    }
    if (!debugTest_)
        testTimeout_.start(std::clamp(QSettings().value("testing/timeoutSeconds", testing::timeoutMs / 1000).toInt(), 1, 600) * 1000);
    startRun(debugTest_);
    if (activeTest_)
        showStatus((debugTest_ ? tr("Debugging test %1…") : tr("Running test %1…")).arg(activeTest_->name));
}

void Window::finishTest(bool passed, const QString& message)
{
    if (!activeTest_)
        return;
    testTimeout_.stop();
    if (!passed && QSettings().value("testing/stopOnFailure", false).toBool())
        pendingTests_.clear();
    auto& result = testResults_[{activeTest_->document, activeTest_->block}];
    result.status = passed ? tr("Passed") : tr("Failed");
    result.duration = tr("%1 ms").arg(testElapsed_.elapsed());
    if (!passed && result.failure.isEmpty())
        result.failure["message"] = message;
    for (int i = 0; i < testTree_->topLevelItemCount(); ++i) {
        auto* row = testTree_->topLevelItem(i);
        if (row->data(0, Qt::UserRole).toStringList() == QStringList{activeTest_->document, activeTest_->block}) {
            row->setText(2, result.status);
            row->setText(3, result.duration);
            break;
        }
    }
    if (debugTest_)
        testDock_->raise();
    updateTestDetails();
    showStatus((passed ? tr("Test passed — %1") : tr("Test failed — %1")).arg(activeTest_->name));
    activeTest_.reset();
    testScratch_.reset();
    QTimer::singleShot(0, this, &Window::advanceTests);
}

} // namespace flow::studio
