#include "compiler/native.h"
#include "compiler/analysis.h"
#include "document/storage.h"
#include "studio/window.h"
#include "studio/sheet.h"

#include <QAction>
#include <QComboBox>
#include <QCompleter>
#include <QContextMenuEvent>
#include <QFileDialog>
#include <QInputDialog>
#include <QJsonArray>
#include <QLineEdit>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStyleFactory>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

#include <array>

namespace {

template<class Dialog, class Configure>
void acceptDialog(Configure configure)
{
    QTimer::singleShot(0, qApp, [configure] {
        auto* dialog = qobject_cast<Dialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        configure(*dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "accept"));
    });
}

void pickFile(const QString& path)
{
    acceptDialog<QFileDialog>([path](QFileDialog& dialog) {
        const QFileInfo file(path);
        dialog.setDirectory(file.absolutePath());
        dialog.selectFile(file.fileName());
    });
}

void editValue(flow::studio::Window& window, const QString& value)
{
    auto* field = window.findChild<QLineEdit*>("blockValue");
    QVERIFY(field && field->isVisible());
    field->setFocus();
    field->selectAll();
    QTest::keyClicks(field, value);
    QTest::keyClick(field, Qt::Key_Return);
}

void insertBlock(flow::studio::Window& window, int index)
{
    auto* library = window.findChild<QTreeWidget*>("blockLibrary");
    auto* add = window.findChild<QPushButton*>("insertBlock");
    QVERIFY(library && add);
    QTreeWidgetItem* block = nullptr;
    for (QTreeWidgetItemIterator it(library); *it; ++it) {
        if ((*it)->data(0, Qt::UserRole).isValid() && (*it)->data(0, Qt::UserRole).toInt() == index) {
            block = *it;
            break;
        }
    }
    QVERIFY(block);
    library->setCurrentItem(block);
    QVERIFY(add->isEnabled());
    add->click();
}

void verifyTabClose(const flow::studio::Window& window, int index)
{
    auto* tabs = window.findChild<QTabWidget*>("sourceTabs");
    QVERIFY(tabs);
    auto* tabBar = tabs->tabBar();
    auto* slot = tabBar->tabButton(index, QTabBar::RightSide);
    QVERIFY(slot);
    auto* close = slot->findChild<QToolButton*>("sourceTabClose");
    QVERIFY(close && close->isVisible());
    const auto tab = tabBar->tabRect(index);
    const QRect button(close->mapTo(tabBar, QPoint()), close->size());
    QVERIFY(tab.contains(button));
    QVERIFY2(tab.right() - button.right() >= 8, qPrintable(QString::number(tab.right() - button.right())));
    QVERIFY(qAbs(tab.center().y() - button.center().y()) <= 2);
}

class Workflow final : public QObject {
    Q_OBJECT

private slots:
    void documentRoundTrip();
    void rejectsInvalidPrograms();
    void studioWorkflow();
    void typedWorkshop();
    void collectionsWorkshop();
    void standardInventory();
    void moduleBoundaries();
    void loopEditing();
    void debugInventory();
    void consoleMethods();
};

void Workflow::documentRoundTrip()
{
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath("main.flow");
    const flow::Document document{"source-id", {
        {"comment", flow::Comment{"Résumé\nwith a comment"}, {}},
        {"global", flow::Global{"message", flow::Type::String, "\"Hello\""}, {}},
        {"event", flow::ApplicationStart{}, {{"action", flow::ConsolePrint{"message"}, {}}},
            {{"guard", flow::Compare{"1", flow::Comparison::Equal, "1"}, {}}}}
    }};
    QVERIFY(flow::storage::write(path, document));
    const auto loaded = flow::storage::readDocument(path);
    QVERIFY(loaded.has_value());
    QVERIFY(*loaded == document);

    QFile before(path);
    QVERIFY(before.open(QIODevice::ReadOnly));
    const auto first = before.readAll();
    before.close();
    QVERIFY(flow::storage::write(path, *loaded));
    QFile after(path);
    QVERIFY(after.open(QIODevice::ReadOnly));
    QCOMPARE(after.readAll(), first);

    auto invalid = flow::storage::encode(document);
    QCOMPARE(invalid["version"].toInt(), 2);
    invalid["version"] = 99;
    QVERIFY(!flow::storage::decodeDocument(invalid));
    auto repeated = document;
    repeated.blocks.back().children.front().id = repeated.blocks.front().id;
    QVERIFY(!flow::storage::write(path, repeated));
    QVERIFY(flow::storage::readDocument(path) == loaded);
    QVERIFY(!flow::validate(flow::Project{"project", "App", {"../outside.flow"}}));
}

void Workflow::rejectsInvalidPrograms()
{
    flow::Document sheet{"sheet", {
        {"global", flow::Global{"message", flow::Type::Integer, "\"Hello\""}, {}},
        {"event", flow::ApplicationStart{}, {{"action", flow::ConsolePrint{"missing"}, {}}}}
    }};
    auto result = flow::analyze(std::span(&sheet, 1));
    QVERIFY(!result);
    QCOMPARE(result.error().code, "FL007");
    QCOMPARE(result.error().location.blockId, "global");

    std::get<flow::Global>(sheet.blocks.front().content).initializer = "5";
    result = flow::analyze(std::span(&sheet, 1));
    QVERIFY(!result);
    QCOMPARE(result.error().code, "FL009");
    QCOMPARE(result.error().location.blockId, "action");

    std::get<flow::ConsolePrint>(sheet.blocks.back().children.front().content).argument = "message";
    result = flow::analyze(std::span(&sheet, 1));
    QVERIFY(result);
    QCOMPARE(result->body.size(), 1);
    QCOMPARE(std::get<flow::Expression>(result->body.front().content).type, flow::Type::Integer);
}

void Workflow::studioWorkflow()
{
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());

    const auto project = directory.filePath("Example.project");
    const auto source = directory.filePath("main.flow");
#ifdef Q_OS_WIN
    const auto executable = directory.filePath("Example.exe");
#else
    const auto executable = directory.filePath("Example");
#endif
    {
        flow::studio::Window window;
        window.show();
        QVERIFY(qApp->palette().color(QPalette::Base).lightness() < 100);

        pickFile(project);
        window.findChild<QAction*>("newProject")->trigger();
        QVERIFY(QFileInfo::exists(project));
        acceptDialog<QInputDialog>([](QInputDialog& dialog) { dialog.setTextValue("main.flow"); });
        window.findChild<QAction*>("newSheet")->trigger();
        QVERIFY(QFileInfo::exists(source));
        verifyTabClose(window, 0);

        insertBlock(window, 0);
        editValue(window, "Startup");
        insertBlock(window, 1);
        editValue(window, "\"Hello, FlowLang!\"");
        insertBlock(window, 2);
        insertBlock(window, 3);
        editValue(window, "value");
        window.findChild<QAction*>("undo")->trigger();
        QCOMPARE(window.findChild<QLineEdit*>("blockValue")->text(), "\"\"");
        window.findChild<QAction*>("redo")->trigger();
        QCOMPARE(window.findChild<QLineEdit*>("blockValue")->text(), "value");

        acceptDialog<QDialog>([](QDialog& dialog) {
            dialog.findChild<QComboBox*>("themeChoice")->setCurrentIndex(1);
        });
        window.findChild<QAction*>("settings")->trigger();
        QVERIFY(qApp->palette().color(QPalette::Base).lightness() > 200);
        verifyTabClose(window, 0);
        auto* tree = window.findChild<QTreeWidget*>("eventSheet");
        QVERIFY(tree->topLevelItem(1)->background(0).color().red() > 230);
        window.findChild<QAction*>("saveSheet")->trigger();
        QVERIFY(window.close());
    }

    {
        flow::studio::Window reopened;
        reopened.show();
        QVERIFY(qApp->palette().color(QPalette::Base).lightness() > 200);
        pickFile(project);
        reopened.findChild<QAction*>("openProject")->trigger();
        auto* tree = reopened.findChild<QTreeWidget*>("eventSheet");
        QVERIFY(tree);
        QCOMPARE(tree->topLevelItemCount(), 3);
        QVERIFY(tree->topLevelItem(0)->text(0).startsWith("Global"));
        QCOMPARE(tree->topLevelItem(1)->text(0), "Startup");
        QVERIFY(tree->dragEnabled());
        QVERIFY(tree->acceptDrops());
        const auto* event = tree->topLevelItem(2);
        const auto mainAction = event->child(0)->text(0);
        tree->setCurrentItem(tree->topLevelItem(2)->child(0));
        tree->setFocus();
        QTest::keyClick(tree, Qt::Key_Delete);
        QCOMPARE(tree->topLevelItemCount(), 3);
        QVERIFY(tree->topLevelItem(2)->child(0)->text(0) == "+ Add action");
        reopened.findChild<QAction*>("undo")->trigger();
        QCOMPARE(tree->topLevelItem(2)->child(0)->text(0), mainAction);

        const auto deleteFromMenu = [&reopened, tree](const QPoint& position, const QString& expected) {
            QTimer::singleShot(0, &reopened, [expected] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                QVERIFY(menu);
                auto* action = menu->findChild<QAction*>("deleteSelection");
                menu->close();
                QVERIFY(action);
                QCOMPARE(action->text(), expected);
                action->trigger();
            });
            QContextMenuEvent context(QContextMenuEvent::Mouse, position, tree->viewport()->mapToGlobal(position));
            QApplication::sendEvent(tree->viewport(), &context);
        };
        const auto actionRow = tree->visualItemRect(tree->topLevelItem(2)->child(0));
        deleteFromMenu(actionRow.center(), "Delete Action");
        QVERIFY(tree->topLevelItem(2)->child(0)->text(0) == "+ Add action");
        reopened.findChild<QAction*>("undo")->trigger();
        QCOMPARE(tree->topLevelItem(2)->child(0)->text(0), mainAction);

        deleteFromMenu(tree->visualItemRect(tree->topLevelItem(1)).center(), "Delete Block");
        QCOMPARE(tree->topLevelItemCount(), 2);
        reopened.findChild<QAction*>("undo")->trigger();
        QCOMPARE(tree->topLevelItem(1)->text(0), "Startup");

        auto* output = reopened.findChild<QPlainTextEdit*>("applicationOutput");
        auto* run = reopened.findChild<QAction*>("runProject");
        run->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), "Hello, FlowLang!\n", 15000);
        QTRY_VERIFY(run->isEnabled());

        tree->setCurrentItem(tree->topLevelItem(2)->child(0));
        editValue(reopened, "\"Output changed\"");
        run->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), "Output changed\n", 15000);
        QTRY_VERIFY(run->isEnabled());
        tree->setCurrentItem(tree->topLevelItem(2), 0);
        insertBlock(reopened, 5);
        editValue(reopened, "\"Assigned before the condition\"");
        tree->setCurrentItem(tree->topLevelItem(2), 0);
        insertBlock(reopened, 4);
        editValue(reopened, "2");
        reopened.findChild<QComboBox*>("comparisonOperator")->setCurrentText(">=");
        insertBlock(reopened, 3);
        editValue(reopened, "value");
        insertBlock(reopened, 4);
        editValue(reopened, "1");
        insertBlock(reopened, 3);
        editValue(reopened, "\"This branch must be skipped\"");
        const auto findComparison = [tree] {
            auto* start = tree->topLevelItem(2);
            for (int row = 0; row < start->childCount(); ++row) {
                if (start->child(row)->text(0).startsWith("Compare"))
                    return start->child(row);
            }
            return static_cast<QTreeWidgetItem*>(nullptr);
        };
        auto* parentCondition = findComparison();
        QVERIFY(parentCondition);
        tree->setCurrentItem(parentCondition, 0);
        insertBlock(reopened, 6);
        editValue(reopened, "1");
        run->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), "Output changed\n", 15000);
        QTRY_VERIFY(run->isEnabled());
        editValue(reopened, "0");
        run->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), "Output changed\nAssigned before the condition\n", 15000);
        QTRY_VERIFY(run->isEnabled());
        reopened.findChild<QAction*>("saveSheet")->trigger();
        const auto saved = flow::storage::readDocument(source);
        QVERIFY(saved);
        QVERIFY(std::holds_alternative<flow::Compare>(saved->blocks.back().children.back().content));
        QCOMPARE(saved->blocks.back().children.back().children.size(), 2);
        QCOMPARE(saved->blocks.back().children.back().conditions.size(), 1);
        QVERIFY(std::holds_alternative<flow::Global>(saved->blocks.front().content));

        pickFile(executable);
        reopened.findChild<QAction*>("publishProject")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(executable), 15000);
        QProcess published;
        published.start(executable, QStringList{});
        QVERIFY2(published.waitForFinished(10000), qPrintable(published.errorString()));
        QCOMPARE(published.exitStatus(), QProcess::NormalExit);
        QCOMPARE(published.exitCode(), 0);
        QCOMPARE(published.readAllStandardOutput().replace("\r\n", "\n"),
                 "Output changed\nAssigned before the condition\n");
        acceptDialog<QInputDialog>([](QInputDialog& dialog) { dialog.setTextValue("application-startup.flow"); });
        reopened.findChild<QAction*>("newSheet")->trigger();
        auto* tabs = reopened.findChild<QTabWidget*>("sourceTabs");
        QCOMPARE(tabs->count(), 2);
        verifyTabClose(reopened, 0);
        verifyTabClose(reopened, 1);
        tabs->setCurrentIndex(0);

        auto* slot = tabs->tabBar()->tabButton(1, QTabBar::RightSide);
        auto* tabClose = slot->findChild<QToolButton*>("sourceTabClose");
        QVERIFY(tabClose);
        QTest::mouseClick(tabClose, Qt::LeftButton);
        QCOMPARE(tabs->count(), 1);
        QVERIFY(reopened.close());
    }
}

void Workflow::typedWorkshop()
{
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const auto manifest = directory.filePath("Event Workshop.project");
    const auto sheetFile = directory.filePath("main.flow");
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/event-workshop/Event Workshop.project"), manifest));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/event-workshop/main.flow"), sheetFile));

    flow::studio::Window window;
    window.show();
    pickFile(manifest);
    window.findChild<QAction*>("openProject")->trigger();
    auto* sheet = window.findChild<flow::studio::Sheet*>();
    QVERIFY(sheet);

    auto* tree = window.findChild<QTreeWidget*>("eventSheet");
    QVERIFY(tree && tree->topLevelItemCount() > 5);
    QVERIFY(tree->topLevelItem(0)->text(0).startsWith("Global"));
    QVERIFY(tree->topLevelItem(3)->text(0).startsWith("Global"));

    const auto original = sheet->document();
    QVERIFY(sheet->dropBlock("run-comment", "types-comment", flow::Placement::Before));
    QCOMPARE(sheet->document().blocks[4].id, "run-comment");
    QVERIFY(!sheet->dropBlock("repeat", "iteration-local", flow::Placement::Inside));
    sheet->history().undo();
    QVERIFY(sheet->document() == original);
    QVERIFY(sheet->dropBlock("run-comment", "repeat", flow::Placement::Inside));
    QCOMPARE(flow::findBlock(sheet->document(), "repeat")->children.back().id, "run-comment");
    sheet->history().undo();
    QVERIFY(sheet->document() == original);

    auto* library = window.findChild<QTreeWidget*>("blockLibrary");
    auto* search = window.findChild<QLineEdit*>("librarySearch");
    QVERIFY(library && search);
    search->setText("loops");
    int visible = 0;
    for (int row = 0; row < library->topLevelItemCount(); ++row) {
        if (!library->topLevelItem(row)->isHidden()) {
            ++visible;
            QCOMPARE(library->topLevelItem(row)->text(0), "Loops");
        }
    }
    QCOMPARE(visible, 1);
    search->clear();

    sheet->selectBlock("print-scaled");
    auto* expression = window.findChild<QLineEdit*>("blockValue");
    const auto previous = expression->text();
    expression->setText("original.scaled(f");
    QTest::keyClick(expression, Qt::Key_Space, Qt::ControlModifier);
    auto* completion = expression->findChild<QCompleter*>();
    QVERIFY(completion);
    QCOMPARE(completion->completionPrefix(), "f");
    QCOMPARE(completion->currentCompletion(), "factor");
    QTest::keyClick(expression, Qt::Key_Escape);
    expression->setText(previous);

    sheet->selectBlock("invoke-add");
    auto* argument = window.findChild<QComboBox*>("callArgument0");
    QVERIFY(argument);
    QCOMPARE(argument->currentText(), "step");
    QVERIFY(argument->findText("step") >= 0);
    QVERIFY(argument->findText("bonus") >= 0);
    QCOMPARE(argument->findText("factor"), -1);
    const auto choice = argument->findText("bonus");
    argument->setCurrentIndex(choice);
    QVERIFY(QMetaObject::invokeMethod(argument, "activated", Qt::DirectConnection, Q_ARG(int, choice)));
    const auto* changed = flow::findBlock(sheet->document(), "invoke-add");
    QVERIFY(changed);
    QCOMPARE(std::get<flow::Invoke>(changed->content).arguments.front(), "bonus");

    const QString expected = "18\n1.25\n9\n5\n6\nfalse\n8\n";
    auto* output = window.findChild<QPlainTextEdit*>("applicationOutput");
    window.findChild<QAction*>("runProject")->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), expected, 15000);
    window.findChild<QAction*>("saveSheet")->trigger();

#ifdef Q_OS_WIN
    const auto executable = directory.filePath("Workshop.exe");
#else
    const auto executable = directory.filePath("Workshop");
#endif
    pickFile(executable);
    window.findChild<QAction*>("publishProject")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(executable), 15000);
    QProcess published;
    published.start(executable, QStringList{});
    QVERIFY2(published.waitForFinished(10000), qPrintable(published.errorString()));
    QCOMPARE(published.exitCode(), 0);
    QCOMPARE(QString::fromUtf8(published.readAllStandardOutput().replace("\r\n", "\n")), expected);
    QVERIFY(window.close());
}

void Workflow::collectionsWorkshop()
{
    using namespace flow;
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const auto manifest = directory.filePath("Collections Workshop.project");
    const auto eventPath = directory.filePath("main.flow");
    const auto typePath = directory.filePath("inventory.types");
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/collections-workshop/Collections Workshop.project"), manifest));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/collections-workshop/main.flow"), eventPath));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/collections-workshop/inventory.types"), typePath));

    flow::studio::Window window;
    window.show();
    pickFile(manifest);
    window.findChild<QAction*>("openProject")->trigger();
    auto* sheet = window.findChild<flow::studio::Sheet*>();
    QVERIFY(sheet);
    auto* eventTree = sheet->findChild<QTreeWidget*>("eventSheet");
    QVERIFY(eventTree->topLevelItem(0)->text(0).endsWith("<empty>"));

    const auto original = sheet->document();
    const auto append = flow::studio::libraryToken(flow::studio::BlockKind::AppendItem);
    QVERIFY(!sheet->dropLibrary(append, {}, Placement::After, true));
    QVERIFY(sheet->dropLibrary(append, "each-stock", Placement::Inside, true));
    QCOMPARE(sheet->document(), original);
    QVERIFY(sheet->dropLibrary(append, "append-pen", Placement::Before, false));
    QVERIFY(std::holds_alternative<CollectionUpdate>(sheet->selectedBlock()->content));
    sheet->history().undo();
    QCOMPARE(sheet->document(), original);

    auto* explorer = window.findChild<QTreeWidget*>("projectExplorer");
    const auto matches = explorer->findItems("inventory.types", Qt::MatchExactly | Qt::MatchRecursive);
    QCOMPARE(matches.size(), 1);
    auto* typeItem = matches.front();
    QCOMPARE(typeItem->parent()->text(0), "Types");
    explorer->itemActivated(typeItem, 0);
    auto* tabs = window.findChild<QTabWidget*>("sourceTabs");
    QVERIFY(tabs);
    auto* typeSheet = qobject_cast<flow::studio::Sheet*>(tabs->currentWidget());
    QVERIFY(typeSheet);
    QCOMPARE(QFileInfo(typeSheet->path()).canonicalFilePath(), QFileInfo(typePath).canonicalFilePath());
    QCOMPARE(typeSheet->document().kind, SheetKind::Types);
    auto* typesTree = typeSheet->findChild<QTreeWidget*>("eventSheet");
    QCOMPARE(typesTree->topLevelItem(0)->text(0), "Enum Status");
    QCOMPARE(typesTree->topLevelItem(0)->child(0)->text(0), "Ready");
    QCOMPARE(typesTree->topLevelItem(0)->child(1)->text(0), "Sold");
    auto* item = typesTree->topLevelItem(1);
    QCOMPARE(item->text(0), "Value Struct Item");
    QCOMPARE(item->child(0)->text(0), "name: string");
    QCOMPARE(item->child(1)->text(0), "price: i64");
    QCOMPARE(item->child(2)->text(0), "status: Status");
    QCOMPARE(item->child(3)->text(0), "Method Item.total");

    auto* output = window.findChild<QPlainTextEdit*>("applicationOutput");
    const QString expected = "\nHello World\nTemporary text\nInventory report\n\nMethod argument\n"
        "8\n5\ntrue\n0\nPencil\n5\nStatus.Ready\n1\nPen\n7\nStatus.Sold\npen box\n5\n0\n0\n"
        "second\nsecond\nfirst\n1\n2\n2\n3\n4\n";
    auto* run = window.findChild<QAction*>("runProject");
    run->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), expected, 15000);

#ifdef Q_OS_WIN
    const auto executable = directory.filePath("Collections.exe");
#else
    const auto executable = directory.filePath("Collections");
#endif
    pickFile(executable);
    window.findChild<QAction*>("publishProject")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(executable), 15000);
    QProcess published;
    published.start(executable, QStringList{});
    QVERIFY2(published.waitForFinished(10000), qPrintable(published.errorString()));
    QCOMPARE(published.exitCode(), 0);
    QCOMPARE(QString::fromUtf8(published.readAllStandardOutput().replace("\r\n", "\n")), expected);

    auto documents = std::vector{sheet->document(), typeSheet->document()};
    std::get<SetGlobal>(findBlock(documents[0], "set-headline")->content).value = "\"unfinished";
    const auto invalid = analyze(documents);
    QVERIFY(!invalid);
    QCOMPARE(invalid.error().location.blockId, "set-headline");
    acceptDialog<QInputDialog>([](QInputDialog& dialog) { dialog.setTextValue("new-types"); });
    window.findChild<QAction*>("newTypesSheet")->trigger();
    const auto newSheet = storage::readDocument(directory.filePath("new-types.types"));
    QVERIFY(newSheet);
    QCOMPARE(newSheet->kind, SheetKind::Types);
    QVERIFY(newSheet->blocks.empty());
    auto* definitions = qobject_cast<flow::studio::Sheet*>(tabs->currentWidget());
    QVERIFY(definitions);
    auto* definitionTree = definitions->findChild<QTreeWidget*>("eventSheet");
    std::vector<std::string> members;
    std::vector<Parameter> fields;
    for (int i = 0; i < 350; ++i) {
        members.push_back("Member" + std::to_string(i));
        fields.push_back({"field" + std::to_string(i), Type::Integer});
    }
    definitions->addBlock(Enum{"LargeEnum", std::move(members)});
    definitions->addBlock(Record{"LargeStruct", false, fields});
    definitions->addBlock(Record{"LargeValue", true, std::move(fields)});
    QCOMPARE(definitionTree->topLevelItemCount(), 3);
    QCOMPARE(definitionTree->topLevelItem(0)->childCount(), 350);
    QCOMPARE(definitionTree->topLevelItem(0)->child(349)->text(0), "Member349");
    for (int row = 1; row <= 2; ++row) {
        auto* declaration = definitionTree->topLevelItem(row);
        QCOMPARE(declaration->childCount(), 350);
        QCOMPARE(declaration->child(349)->text(0), "field349: i64");
    }
    definitionTree->topLevelItem(0)->setExpanded(false);
    definitions->setTheme(flow::studio::Theme::Light);
    QVERIFY(!definitionTree->topLevelItem(0)->isExpanded());
    while (definitions->history().canUndo())
        definitions->history().undo();
    QVERIFY(window.close());
}

void Workflow::standardInventory()
{
    using namespace flow;
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const auto manifest = directory.filePath("JSON Inventory.project");
    const auto inventoryPath = directory.filePath("inventory.json");
    const auto reportPath = directory.filePath("restock.txt");
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/JSON Inventory.project"), manifest));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/main.flow"), directory.filePath("main.flow")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/inventory.json"), inventoryPath));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/report.flow"), directory.filePath("report.flow")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/Inventory.module"), directory.filePath("Inventory.module")));

    flow::studio::Window window;
    window.show();
    pickFile(manifest);
    window.findChild<QAction*>("openProject")->trigger();
    auto* sheet = window.findChild<flow::studio::Sheet*>();
    auto* tree = sheet->findChild<QTreeWidget*>("eventSheet");
    auto* library = window.findChild<QTreeWidget*>("blockLibrary");
    auto* search = window.findChild<QLineEdit*>("librarySearch");
    QVERIFY(tree && library && search);

    const auto original = sheet->document();
    sheet->selectBlock("write");
    auto* argument = window.findChild<QComboBox*>("callArgument0");
    QVERIFY(argument);
    QCOMPARE(argument->currentText(), "destination");
    QVERIFY(argument->findText("source") >= 0);
    QVERIFY(argument->findText("onWatch") < 0);
    const auto checkLibrarySection = [library](const QString& title, const QString& section) {
        const auto entries = library->findItems(title, Qt::MatchExactly | Qt::MatchRecursive);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.front()->parent()->text(0), section);
        QCOMPARE(entries.front()->parent()->parent()->text(0), "Standard Library");
    };
    checkLibrarySection("Console.Print", "Console");
    checkLibrarySection("Declare List", "Collections");
    checkLibrarySection("Json.Items", "JSON");

    search->setText("Json.Items");
    const auto entries = library->findItems("Json.Items", Qt::MatchExactly | Qt::MatchRecursive);
    QCOMPARE(entries.size(), 1);
    QVERIFY(!entries.front()->isHidden());
    QVERIFY(entries.front()->parent()->isExpanded());
    QVERIFY(entries.front()->parent()->parent()->isExpanded());
    const auto print = library->findItems("Console.Print", Qt::MatchExactly | Qt::MatchRecursive);
    QCOMPARE(print.size(), 1);
    QVERIFY(print.front()->isHidden());
    search->clear();

    const auto actionNamed = [](const QMenu& menu, const QString& label) -> QAction* {
        for (auto* action : menu.actions())
            if (action->text() == label)
                return action;
        return nullptr;
    };
    QTimer::singleShot(0, &window, [actionNamed] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        QVERIFY(menu);
        menu->close();
        QVERIFY(actionNamed(*menu, "Set Variable"));
        QVERIFY(!actionNamed(*menu, "Console.Print"));
        QVERIFY(!actionNamed(*menu, "Collections"));
        auto* standard = actionNamed(*menu, "Standard Library");
        QVERIFY(standard && standard->menu());
        auto* console = actionNamed(*standard->menu(), "Console");
        auto* collections = actionNamed(*standard->menu(), "Collections");
        QVERIFY(console && console->menu());
        QVERIFY(collections && collections->menu());
        QVERIFY(actionNamed(*console->menu(), "Console.Print"));
        QVERIFY(actionNamed(*collections->menu(), "Declare List"));
        QVERIFY(actionNamed(*standard->menu(), "JSON"));
    });
    auto* start = tree->topLevelItem(1);
    tree->itemClicked(start->child(start->childCount() - 1), 0);

    auto source = tree->model()->match(tree->model()->index(0, 0), Qt::UserRole,
        QStringLiteral("source"), 1, Qt::MatchExactly | Qt::MatchRecursive);
    auto destination = tree->model()->match(tree->model()->index(0, 0), Qt::UserRole,
        QStringLiteral("destination"), 1, Qt::MatchExactly | Qt::MatchRecursive);
    QCOMPARE(source.size(), 1);
    QCOMPARE(destination.size(), 1);
    tree->selectionModel()->setCurrentIndex(source.front(), QItemSelectionModel::ClearAndSelect);
    tree->selectionModel()->select(destination.front(), QItemSelectionModel::Select);
    window.findChild<QAction*>("duplicateBlocks")->trigger();
    const auto* app = findBlock(sheet->document(), "app");
    QCOMPARE(std::get<Local>(app->children[1].content).declaration.name, "source_copy");
    QCOMPARE(std::get<Local>(app->children[3].content).declaration.name, "destination_copy");
    QVERIFY(app->children[0].id != app->children[1].id);
    sheet->history().undo();
    QCOMPARE(sheet->document(), original);
    QCOMPARE(tree->selectionModel()->selectedIndexes().size(), 2);

    window.findChild<QAction*>("copyBlocks")->trigger();
    sheet->selectBlock("watchLimit");
    window.findChild<QAction*>("pasteBlocks")->trigger();
    QCOMPARE(std::get<Local>(findBlock(sheet->document(), "app")->children[4].content).declaration.name, "source_copy");
    sheet->history().undo();
    QCOMPARE(sheet->document(), original);

    sheet->selectBlock("file-found");
    sheet->duplicateBlocks();
    const auto project = storage::readProject(manifest);
    QVERIFY(project);
    const auto duplicated = storage::loadSources(manifest, *project, [&](const QString& path) -> std::expected<Document, QString> {
        return path == sheet->path() ? std::expected<Document, QString>(sheet->document()) : storage::readDocument(path);
    });
    QVERIFY(duplicated);
    QVERIFY(analyze(duplicated->documents));
    const auto sources = storage::loadSources(manifest, *project);
    QVERIFY(sources);
    const auto inventory = analyze(sources->documents);
    QVERIFY(inventory);
    for (const auto& target : publishTargets()) {
        const auto object = emitNativeObject(*inventory, target.triple);
        QVERIFY2(object.has_value(), object ? "" : object.error().c_str());
        const auto byte = [&object](std::size_t offset) { return static_cast<unsigned char>((*object)[offset]); };
        const auto machine = [&](std::size_t offset) { return byte(offset) | (byte(offset + 1) << 8); };
        if (target.platform == Platform::Windows)
            QCOMPARE(machine(0), target.architecture == Architecture::X64 ? 0x8664 : 0xaa64);
        else if (target.platform == Platform::Linux) {
            QVERIFY(object->starts_with("\x7f" "ELF"));
            QCOMPARE(machine(18), target.architecture == Architecture::X64 ? 62 : 183);
        } else {
            QVERIFY(object->starts_with("\xcf\xfa\xed\xfe"));
            QCOMPARE(byte(4), target.architecture == Architecture::X64 ? 7 : 12);
            QCOMPARE(byte(7), 1);
        }
    }
    QCOMPARE(findBlock(sheet->document(), "app")->children.size(), findBlock(original, "app")->children.size() + 2);
    sheet->history().undo();
    QCOMPARE(sheet->document(), original);

    const QByteArray expected = "Inventory restock report\nPencils: 3\nPaper clips: 0\n"
        "On watch: 1\nWell stocked: 1\nSkipped rows: 3\n";
    const auto report = [&] {
        QFile file(reportPath);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    };
    auto* run = window.findChild<QAction*>("runProject");
    auto* output = window.findChild<QPlainTextEdit*>("applicationOutput");
    run->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), "Wrote restock.txt\n", 15000);
    QCOMPARE(report(), expected);

#ifdef Q_OS_WIN
    const auto executable = directory.filePath("Inventory.exe");
#else
    const auto executable = directory.filePath("Inventory");
#endif
    pickFile(executable);
    window.findChild<QAction*>("publishProject")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(executable), 15000);
    QVERIFY(QFile::remove(reportPath));
    QProcess published;
    published.setWorkingDirectory(directory.path());
    published.start(executable, QStringList{});
    QVERIFY(published.waitForFinished(10000));
    QCOMPARE(published.exitCode(), 0);
    QCOMPARE(published.readAllStandardOutput().replace("\r\n", "\n"), "Wrote restock.txt\n");
    QCOMPARE(report(), expected);

    auto* profile = window.findChild<QAction*>("profileProject");
    auto* timings = window.findChild<QTreeWidget*>("profileResults");
    QVERIFY(profile && timings);
    profile->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(timings->topLevelItemCount() >= 4, 15000);
    const auto reads = timings->findItems("Inventory.ReadQuantity", Qt::MatchExactly);
    QCOMPARE(reads.size(), 1);
    QCOMPARE(reads.front()->text(1), "7");
    QTRY_VERIFY_WITH_TIMEOUT(run->isEnabled(), 15000);

    QVERIFY(QFile::remove(inventoryPath));
    run->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), "inventory.json was not found.\n", 15000);
    QVERIFY(window.close());
}

void Workflow::moduleBoundaries()
{
    using namespace flow;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto manifest = directory.filePath("Modules.project");
    const auto modulePath = directory.filePath("Library.module");
    const auto helperPath = directory.filePath("Helpers.module");
    const Project project{"modules", "Modules", {"main.flow"}, {"Library.module"}};
    Document library{"library", {
        {"item", Record{"Item", true, {{"quantity", Type::Integer}}}, {}, {}, true},
        {"private", Routine{"Private", {}, Type::Integer}, {{"two", Return{"2"}, {}}}},
        {"public", Routine{"Public", {}, std::string("Optional<Item>")},
            {{"construct", Return{"Some(Item(Private()))"}, {}}}, {}, true}
    }, SheetKind::Module, "Library"};
    const Document helpers{"helpers", {}, SheetKind::Module, "Helpers", {"Library.module"}};
    Document main{"main", {
        {"start", ApplicationStart{}, {
            {"item-result", Local{{"item", std::string("Optional<Library.Item>"), "Library.Public()"}}, {}},
            {"use", ConsolePrint{"item.Value.quantity"}, {}}
        }}
    }};
    QVERIFY(storage::write(manifest, project));
    QVERIFY(storage::write(modulePath, library));
    QVERIFY(storage::write(helperPath, helpers));
    const auto mainPath = directory.filePath("main.flow");
    QVERIFY(storage::write(mainPath, main));
    auto sources = storage::loadSources(manifest, project);
    QVERIFY(sources);
    QCOMPARE(sources->documents.size(), 2);
    const auto program = analyze(sources->documents);
    QVERIFY2(program, program ? "" : program.error().message.c_str());
    QVERIFY(emitNativeObject(*program));
    const auto scope = flow::studio::symbolsAt(sources->documents, main.id, "use");
    const auto calls = flow::studio::callableTargets(scope);
    QCOMPARE(calls.size(), 1);
    QCOMPARE(calls.front().target, "Library.Public");
    QCOMPARE(calls.front().blockId, "public");
    QCOMPARE(typeName(calls.front().signature.result), "Optional<Library.Item>");

    auto* action = findBlock(main, "use");
    action->content = ConsolePrint{"Library.Private()"};
    QVERIFY(storage::write(mainPath, main));
    sources = storage::loadSources(manifest, project);
    QVERIFY(sources);
    const auto privateCall = analyze(sources->documents);
    QVERIFY(!privateCall);
    QCOMPARE(privateCall.error().location.blockId, "use");
    QVERIFY(privateCall.error().message.find("private") != std::string::npos);

    library.imports = {"Helpers.module"};
    QVERIFY(storage::write(modulePath, library));
    const auto cycle = storage::loadSources(manifest, project);
    QVERIFY(!cycle);
    QVERIFY(cycle.error().contains("Circular module import"));
    QVERIFY(QFile::remove(helperPath));
    const auto missing = storage::loadSources(manifest, project);
    QVERIFY(!missing);
    QVERIFY(missing.error().contains("Module not found"));
}

void Workflow::consoleMethods()
{
    using namespace flow;
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const auto manifest = directory.filePath("Console Methods.project");
    const auto source = directory.filePath("main.flow");
    const Document document{"console-methods", {
        {"start", ApplicationStart{}, {
            {"text", Local{{"name", Type::String, ""}}, {}},
            {"list", Local{{"list", std::string("List<string>"), "List(\"one\", \"two\\nlines\")"}}, {}},
            {"array", Local{{"numbers", std::string("Array<i64>"), "Array(1, 2, 3)"}}, {}},
            {"dictionary", Local{{"lookup", std::string("Dictionary<string, List<string>>"),
                "Dictionary(\"letters\", list)"}}, {}},
            {"prompt", Invoke{"Console.Write", {"\"Name: \""}, {}}, {}},
            {"flush", Invoke{"Console.Flush", {}, {}}, {}},
            {"read", Invoke{"Console.ReadLine", {}, "name"}, {}},
            {"print-name", ConsolePrint{"name"}, {}},
            {"print-list", ConsolePrint{"list"}, {}},
            {"print-array", ConsolePrint{"numbers"}, {}},
            {"print-dictionary", ConsolePrint{"lookup"}, {}},
            {"print-before-eof", ConsolePrint{"Console.EndOfInput()"}, {}},
            {"read-again", Invoke{"Console.ReadLine", {}, "name"}, {}},
            {"print-eof", ConsolePrint{"Console.EndOfInput()"}, {}},
        }},
    }};
    QVERIFY(storage::write(manifest, Project{"console-methods-project", "Console Methods", {"main.flow"}}));
    QVERIFY(storage::write(source, document));

    flow::studio::Window window;
    window.show();
    pickFile(manifest);
    window.findChild<QAction*>("openProject")->trigger();
    auto* run = window.findChild<QAction*>("runProject");
    auto* output = window.findChild<QPlainTextEdit*>("applicationOutput");
    auto* input = window.findChild<QLineEdit*>("consoleInput");
    auto* end = window.findChild<QPushButton*>("consoleEndInput");
    QVERIFY(run && output && input && end);
    run->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(input->isVisible(), 15000);
    QTRY_COMPARE(output->toPlainText(), "Name: ");
    const auto entered = QString::fromUtf8("Camille");
    input->setText(entered);
    QTest::keyClick(input, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(end->isVisible(), 15000);
    end->click();
    const QString expected = "Name: Camille\n[\"one\", \"two\\nlines\"]\n[1, 2, 3]\n"
        "{\"letters\": [\"one\", \"two\\nlines\"]}\nfalse\ntrue\n";
    QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), expected, 15000);
    QTRY_VERIFY(run->isEnabled());

#ifdef Q_OS_WIN
    const auto executable = directory.filePath("Console.exe");
#else
    const auto executable = directory.filePath("Console");
#endif
    pickFile(executable);
    window.findChild<QAction*>("publishProject")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(executable), 15000);
    QProcess published;
    published.start(executable, QStringList{});
    QVERIFY(published.waitForStarted());
    published.write(entered.toUtf8() + '\n');
    published.closeWriteChannel();
    QVERIFY(published.waitForFinished(10000));
    QCOMPARE(published.exitCode(), 0);
    QCOMPARE(QString::fromUtf8(published.readAllStandardOutput().replace("\r\n", "\n")), expected);
    QVERIFY(window.close());
}

void Workflow::loopEditing()
{
    using namespace flow;
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const auto manifest = directory.filePath("Loop Editing.project");
    const auto source = directory.filePath("main.flow");
    const Document original{"loop-sheet", {
        {"start", ApplicationStart{}, {
            {"counter", Local{{"counter", Type::Integer, "0"}}, {}},
            {"repeat", Repeat{"3", {}}, {
                {"increase", SetVariable{"counter", "1", AssignmentOperation::Increase}, {}},
                {"print-counter", ConsolePrint{"counter"}, {}},
            }},
            {"forward", ForRange{"1", "5", "2", "index"}, {
                {"print-forward", ConsolePrint{"index"}, {}},
            }},
            {"backward", ForRange{"4", "2", "-2", "index"}, {
                {"print-backward", ConsolePrint{"index"}, {}},
            }},
            {"boundary", ForRange{"9223372036854775807", "9223372036854775807", "1", "index"}, {
                {"print-boundary", ConsolePrint{"index"}, {}},
            }},
        }},
    }};
    QVERIFY(storage::write(manifest, Project{"loop-project", "Loop Editing", {"main.flow"}}));
    QVERIFY(storage::write(source, original));

    flow::studio::Window window;
    window.show();
    pickFile(manifest);
    window.findChild<QAction*>("openProject")->trigger();
    auto* sheet = window.findChild<flow::studio::Sheet*>();
    auto* tree = sheet->findChild<QTreeWidget*>("eventSheet");
    QVERIFY(tree);
    QCOMPARE(tree->columnCount(), 1);
    const auto* event = tree->topLevelItem(0);
    QCOMPARE(event->child(0)->text(0).section(' ', 0, 0), "Local");
    QCOMPARE(event->child(1)->child(0)->text(0).section(' ', 0, 0), "Increase");
    QCOMPARE(event->child(event->childCount() - 1)->text(0), "+ Add action");
    QVERIFY(sheet->dropBlock("print-counter", "start", Placement::InsideEnd));
    QCOMPARE(findBlock(sheet->document(), "repeat")->children.size(), 1u);
    QCOMPARE(findBlock(sheet->document(), "start")->children.back().id, "print-counter");
    sheet->history().undo();
    QCOMPARE(sheet->document(), original);
    QVERIFY(sheet->dropBlock("print-counter", "repeat", Placement::After));
    QCOMPARE(findBlock(sheet->document(), "start")->children[2].id, "print-counter");

    sheet->selectBlock("increase");
    const auto matches = tree->model()->match(tree->model()->index(0, 0), Qt::UserRole,
        QStringLiteral("increase"), 1, Qt::MatchExactly | Qt::MatchRecursive);
    QCOMPARE(matches.size(), 1);
    auto* item = tree->itemFromIndex(matches.front());
    tree->itemDoubleClicked(item, 0);
    auto* inlineEditor = sheet->findChild<QWidget*>("inlineExpressionEditor");
    QVERIFY(inlineEditor);
    auto* plus = inlineEditor->findChild<QPushButton*>("expressionOperator_+");
    QVERIFY(plus);
    plus->click();
    auto* apply = inlineEditor->findChild<QPushButton*>("applyInlineExpression");
    QVERIFY(apply);
    apply->click();
    QCOMPARE(std::get<SetVariable>(findBlock(sheet->document(), "increase")->content).value, "(1 + 1)");
    sheet->history().undo();
    QCOMPARE(std::get<SetVariable>(findBlock(sheet->document(), "increase")->content).value, "1");
    sheet->history().redo();

    const auto forToken = flow::studio::libraryToken(flow::studio::BlockKind::For);
    QVERIFY(sheet->dropLibrary(forToken, "boundary", Placement::After, true));
    sheet->selectBlock("forward");
    QCOMPARE(window.findChild<QLineEdit*>("forStep")->text(), "2");
    window.findChild<QAction*>("saveSheet")->trigger();
    const auto saved = storage::readDocument(source);
    QVERIFY(saved);
    QCOMPARE(*saved, sheet->document());

    auto* run = window.findChild<QAction*>("runProject");
    auto* output = window.findChild<QPlainTextEdit*>("applicationOutput");
    run->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(output->toPlainText(), "6\n1\n3\n5\n4\n2\n9223372036854775807\n", 15000);
    QVERIFY(window.close());
}

void Workflow::debugInventory()
{
    using namespace flow::studio;
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const auto manifest = directory.filePath("JSON Inventory.project");
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/JSON Inventory.project"), manifest));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/main.flow"), directory.filePath("main.flow")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/report.flow"), directory.filePath("report.flow")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/Inventory.module"), directory.filePath("Inventory.module")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../examples/json-inventory/inventory.json"), directory.filePath("inventory.json")));

    {
        Window window;
        window.show();
        pickFile(manifest);
        window.findChild<QAction*>("openProject")->trigger();
        auto* tabs = window.findChild<QTabWidget*>("sourceTabs");
        auto* app = qobject_cast<Sheet*>(tabs->currentWidget());
        QVERIFY(app);
        auto* start = window.findChild<QAction*>("debugProject");
        auto* breakpoint = window.findChild<QAction*>("toggleBreakpoint");
        auto* resume = window.findChild<QAction*>("debugContinue");
        auto* into = window.findChild<QAction*>("debugStepInto");
        auto* over = window.findChild<QAction*>("debugStepOver");
        auto* out = window.findChild<QAction*>("debugStepOut");
        auto* stack = window.findChild<QTreeWidget*>("debugCallStack");
        auto* locals = window.findChild<QTreeWidget*>("debugLocals");
        auto* watches = window.findChild<QTreeWidget*>("debugWatches");
        auto* watchInput = window.findChild<QLineEdit*>("debugWatchInput");
        auto* addWatch = window.findChild<QPushButton*>("addDebugWatch");
        QVERIFY(start && breakpoint && resume && into && over && out && stack && locals && watches && watchInput && addWatch);

        const auto selected = [&] {
            auto* sheet = qobject_cast<Sheet*>(tabs->currentWidget());
            return sheet ? QString::fromStdString(sheet->selectedId()) : QString{};
        };
        const auto valueAt = [](QTreeWidget* tree, const QString& name) {
            const auto items = tree->findItems(name, Qt::MatchExactly | Qt::MatchRecursive);
            return items.isEmpty() ? QString{} : items.front()->text(1);
        };
        const auto add = [&](const QString& expression) {
            watchInput->setText(expression);
            addWatch->click();
        };
        start->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "app");
        QCOMPARE(stack->topLevelItemCount(), 1);
        QVERIFY(!out->isEnabled());
        add("entries.Count");
        add("row + 1");
        add("quantity + 1");
        add("entry.quantity + 1");
        QCOMPARE(valueAt(watches, "row + 1"), "row is out of scope");

        app->selectBlock("loaded");
        breakpoint->trigger();
        resume->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "loaded");
        breakpoint->trigger();
        into->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "load-items");
        QCOMPARE(stack->topLevelItem(0)->text(0), "Inventory.LoadItems");
        QCOMPARE(stack->topLevelItem(0)->text(1), "Inventory.module");
        out->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);

        app->selectBlock("append-row");
        breakpoint->trigger();
        resume->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "append-row");
        QCOMPARE(valueAt(locals, "row"), "0");
        QCOMPARE(valueAt(locals, "entries"), "7 items");
        QCOMPARE(valueAt(watches, "entries.Count"), "7");
        QCOMPARE(valueAt(watches, "row + 1"), "1");
        QCOMPARE(valueAt(watches, "entry.quantity + 1"), "4");
        const auto before = app->document();
        app->editBlock(flow::Comment{"changed while paused"});
        QCOMPARE(app->document(), before);

        over->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(stack->topLevelItemCount(), 1);
        QCOMPARE(selected(), "inventory-loop");
        resume->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "append-row");
        QCOMPARE(valueAt(watches, "row + 1"), "3");
        breakpoint->trigger();

        into->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "format-restock");
        QCOMPARE(stack->topLevelItemCount(), 2);
        QCOMPARE(stack->topLevelItem(0)->text(0), "FormatRestockLine");
        QCOMPARE(stack->topLevelItem(0)->text(1), "report.flow");
        QCOMPARE(valueAt(locals, "name"), "\"Paper clips\"");
        QCOMPARE(valueAt(watches, "quantity + 1"), "1");
        stack->setCurrentItem(stack->topLevelItem(1));
        QCOMPARE(selected(), "append-row");
        QCOMPARE(valueAt(watches, "row + 1"), "3");
        stack->setCurrentItem(stack->topLevelItem(0));

        over->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "format-quantity-call");
        into->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "format-quantity");
        QCOMPARE(stack->topLevelItemCount(), 3);
        QCOMPARE(valueAt(locals, "value"), "0");
        out->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(selected(), "format-line-return");
        QCOMPARE(valueAt(locals, "formattedQuantity"), "\"0\"");
        out->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
        QCOMPARE(stack->topLevelItemCount(), 1);
        QCOMPARE(selected(), "inventory-loop");
        resume->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(start->isEnabled(), 15000);
        QCOMPARE(stack->topLevelItemCount(), 0);
        auto* output = window.findChild<QPlainTextEdit*>("applicationOutput");
        QCOMPARE(output->toPlainText(), "Wrote restock.txt\n");
        QFile report(directory.filePath("restock.txt"));
        QVERIFY(report.open(QIODevice::ReadOnly));
        QCOMPARE(report.readAll(), "Inventory restock report\nPencils: 3\nPaper clips: 0\n"
                                   "On watch: 1\nWell stocked: 1\nSkipped rows: 3\n");

        app->selectBlock("app");
        breakpoint->trigger();
        QVERIFY(window.close());
    }
    Window reopened;
    reopened.show();
    pickFile(manifest);
    reopened.findChild<QAction*>("openProject")->trigger();
    auto* watches = reopened.findChild<QTreeWidget*>("debugWatches");
    QCOMPARE(watches->topLevelItemCount(), 4);
    reopened.findChild<QAction*>("debugProject")->trigger();
    auto* resume = reopened.findChild<QAction*>("debugContinue");
    QTRY_VERIFY_WITH_TIMEOUT(resume->isEnabled(), 15000);
    const auto status = reopened.statusBar()->findChildren<QLabel*>();
    QVERIFY(std::ranges::any_of(status, [](const QLabel* label) { return label->text() == "Paused at breakpoint."; }));
    reopened.findChild<QAction*>("stopProject")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(reopened.findChild<QAction*>("debugProject")->isEnabled(), 15000);
    QVERIFY(reopened.close());
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QApplication::setOrganizationName("FlowLangTests");
    QApplication::setApplicationName("FlowLang Studio Tests");
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    Workflow tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "workflow.moc"
