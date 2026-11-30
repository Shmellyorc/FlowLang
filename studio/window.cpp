#include "studio/window.h"

#include "compiler/native.h"
#include "compiler/expression.h"
#include "execution/publish.h"
#include "document/storage.h"
#include "studio/sheet.h"
#include "studio/debugger.h"
#include "studio/icons.h"
#include "studio/expressionedit.h"

#include <QAction>
#include <QCloseEvent>
#include <QClipboard>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDrag>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStringListModel>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>

namespace flow::studio {
namespace {

QString text(const std::string& value)
{
    return QString::fromStdString(value);
}

QString withExtension(QString path, const QString& suffix)
{
    if (!path.endsWith(suffix, Qt::CaseInsensitive))
        path += suffix;
    return path;
}


DeclaredType parseType(const QString& value)
{
    auto name = value.trimmed().toStdString();
    if (const auto builtin = builtinType(name))
        return *builtin;
    return name;
}

QStringList choicesFor(const SheetSymbols& symbols, const DeclaredType* expected = nullptr)
{
    QStringList result;
    if (expected) {
        if (const auto example = defaultValue(*expected); !example.empty())
            result.push_back(QString::fromUtf8(example));
        if (*expected == DeclaredType{Type::Boolean})
            result.push_back("true");
    } else {
        result = {"0", "true", "false", "\"\""};
    }
    for (const auto& variable : symbols.variables)
        if (!expected || typeName(variable.type) == typeName(*expected))
            result.push_back(QString::fromStdString(variable.name));
    for (const auto& enumeration : symbols.enums)
        if (!expected || typeName(*expected) == enumeration.name)
            for (const auto& member : enumeration.members)
                result.push_back(text(enumeration.name) + '.' + text(member));
    if (!expected || typeName(*expected) == "i64")
        for (const auto& variable : symbols.variables)
            if (collectionTypeName(typeName(variable.type)))
                result.push_back(text(variable.name) + QStringLiteral(".Count"));
    for (const auto& [routine, document, block] : symbols.routines)
        if (routine.owner.empty() && routine.parameters.empty() && routine.result != DeclaredType{Type::Void} &&
            (!expected || typeName(routine.result) == typeName(*expected)))
            result.push_back(QString::fromStdString(routine.name) + "()");
    result.removeDuplicates();
    return result;
}

void setCompletion(QLineEdit& field, const QStringList& options)
{
    auto* completer = field.completer();
    if (!completer) {
        completer = new QCompleter(new QStringListModel(&field), &field);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        field.setCompleter(completer);
    }
    if (auto* model = qobject_cast<QStringListModel*>(completer->model()))
        model->setStringList(options);
}

void updateChoices(QComboBox& editor, const QStringList& choices, const QString& current)
{
    const QSignalBlocker choiceSignals(&editor);
    editor.clear();
    editor.addItems(choices);
    editor.setCurrentText(current);
}

QString builtinCategory(std::string_view name)
{
    if (name.starts_with("File.")) return QObject::tr("Files");
    if (name.starts_with("Path.")) return QObject::tr("Paths");
    if (name.starts_with("Json.")) return QObject::tr("JSON");
    return QString::fromUtf8(name.substr(0, name.find('.')));
}

const Builtin* findBuiltin(std::string_view target)
{
    const auto found = std::ranges::find(builtins, target, &Builtin::name);
    return found == std::end(builtins) ? nullptr : found;
}

QString entryToken(const QTreeWidgetItem* item)
{
    if (!item || item->isDisabled() || item->isHidden())
        return {};
    if (const auto kind = item->data(0, Qt::UserRole); kind.isValid())
        return libraryToken(static_cast<BlockKind>(kind.toInt()));
    if (const auto builtin = item->data(0, Qt::UserRole + 2); builtin.isValid())
        return QStringLiteral("standard:") + builtin.toString();
    if (const auto target = item->data(0, Qt::UserRole + 1); target.isValid())
        return QStringLiteral("call:") + target.toString();
    return {};
}

class LibraryTree final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

protected:
    void startDrag(Qt::DropActions) override
    {
        const auto token = entryToken(currentItem());
        if (token.isEmpty())
            return;
        auto* drag = new QDrag(this);
        auto* data = new QMimeData;
        data->setData(libraryMimeType, token.toUtf8());
        drag->setMimeData(data);
        drag->exec(Qt::CopyAction);
        drag->deleteLater();
    }
};

class DockHeader final : public QWidget {
public:
    explicit DockHeader(QDockWidget* dock) : QWidget(dock) { setFixedHeight(34); }

    QSize sizeHint() const override { return {QWidget::sizeHint().width(), heightHint_}; }
    QSize minimumSizeHint() const override { return sizeHint(); }

    void setCompact(bool compact)
    {
        const int newHeight = compact ? 0 : 34;
        if (newHeight != heightHint_) {
            heightHint_ = newHeight;
            setFixedHeight(newHeight);
            updateGeometry();
        }
    }

private:
    int heightHint_ = 34;
};

class InspectorCombo final : public QComboBox {
public:
    using QComboBox::QComboBox;

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QComboBox::paintEvent(event);
        QStyleOptionComboBox option;
        initStyleOption(&option);
        const QRect dropDown = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        QPainter painter(this);
        painter.translate(dropDown.center());
        painter.rotate(90);
        paintIcon(painter, QRectF(-6.5, -6.5, 13, 13), Icon::Chevron, palette().color(QPalette::ButtonText));
    }
};


} // namespace

Window::Window(QWidget* parent) : QMainWindow(parent)
{
    setObjectName("studioWindow");
    setWindowTitle(tr("FlowLang Studio"));
    resize(1540, 875);
    setWindowIcon(icon(Icon::Brand));
    setDockNestingEnabled(true);
    setDockOptions(dockOptions() | QMainWindow::AllowNestedDocks);
    setTabPosition(Qt::RightDockWidgetArea, QTabWidget::North);
    setTabPosition(Qt::BottomDockWidgetArea, QTabWidget::North);

    buildDocks();
    buildActions();

    auto* ready = new QLabel(this);
    ready->setFixedSize(8, 8);
    ready->setStyleSheet("background: #1ac85c; border-radius: 4px;");
    ready->setAccessibleName(tr("Studio is open"));
    statusBar()->setSizeGripEnabled(false);
    statusBar()->setContentsMargins(7, 0, 8, 0);
    statusBar()->addWidget(ready);
    statusText_ = new QLabel(this);
    statusBar()->addWidget(statusText_, 1);
    selectionText_ = new QLabel(this);
    statusBar()->addPermanentWidget(selectionText_);
    auto* version = new QLabel(tr("FlowLang   %1").arg(FLOWLANG_VERSION), this);
    version->setObjectName("studioVersion");
    version->setMargin(5);
    statusBar()->addPermanentWidget(version);
    showStatus(tr("Ready"));

    const QSettings preferences;
    originalLayout_ = saveState();
    restoreGeometry(preferences.value("window/geometry").toByteArray());
    const bool restored = restoreState(preferences.value("window/layout").toByteArray());
    updateDockHeaders();
    if (!restored || preferences.value("window/layoutVersion").toInt() < 3)
        QTimer::singleShot(0, this, &Window::sizeDefaultDocks);
    changeTheme(preferences.value("appearance/theme").toString() == "light" ? Theme::Light : Theme::Dark);

    connect(&runner_, &QProcess::started, this, [this] {
        runner_.write(runPayload_);
        runPayload_.clear();
    });
    connect(&runner_, &QProcess::readyReadStandardOutput, this, [this] {
        writeOutput(outputDecoder_(runner_.readAllStandardOutput()));
    });
    connect(&runner_, &QProcess::readyReadStandardError, this, [this] { readRunnerMessages(); });
    connect(&runner_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        writeOutput(outputDecoder_(runner_.readAllStandardOutput()));
        readRunnerMessages(true);
        consoleInputRow_->hide();
        const auto message = status == QProcess::NormalExit ? tr("Application exited with code %1.").arg(code)
                                                            : tr("Application terminated.");
        if (debugging_)
            resetDebugger(message);
        showStatus(message);
        updateActions();
    });
    connect(&runner_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            diagnosticFor("FL104", runner_.errorString());
            runPayload_.clear();
            if (debugging_)
                resetDebugger(tr("Debugger could not start."));
        }
        updateActions();
    });
    connect(&linker_, &QProcess::finished, this, &Window::finishPublish);
    connect(&linker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            diagnosticFor("FL203", linker_.errorString());
            stagedPublish_.reset();
            updateActions();
        }
    });
    updateActions();
}

Window::~Window() = default;

void Window::buildDocks()
{
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName("sourceTabs");
    tabs_->setMovable(true);
    tabs_->setDocumentMode(false);
    setCentralWidget(tabs_);
    connect(tabs_, &QTabWidget::tabCloseRequested, this, &Window::closeSheet);
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        auto* active = currentSheet();
        histories_.setActiveStack(active && !debugging_ ? &active->history() : nullptr);
        if (active && explorer_) {
            for (QTreeWidgetItemIterator it(explorer_); *it; ++it) {
                if ((*it)->data(0, Qt::UserRole).toString() == active->path()) {
                    explorer_->setCurrentItem(*it);
                    break;
                }
            }
        }
        updateProperties();
    });

    const auto dock = [this](const QString& title, const QString& id, Icon glyph,
                             QWidget* content, Qt::DockWidgetArea area) {
        auto* panel = new QDockWidget(title, this);
        panel->setObjectName(id);
        panel->setWindowIcon(icon(glyph));

        auto* header = new DockHeader(panel);
        header->setObjectName("dockHeader");
        auto* headerLayout = new QHBoxLayout(header);
        headerLayout->setContentsMargins(8, 1, 4, 1);
        headerLayout->setSpacing(6);
        auto* mark = new QLabel(header);
        mark->setObjectName("dockMark");
        mark->setProperty("glyph", static_cast<int>(glyph));
        mark->setPixmap(icon(glyph).pixmap(18, 18));
        mark->setAttribute(Qt::WA_TransparentForMouseEvents);
        headerLayout->addWidget(mark);
        auto* label = new QLabel(title, header);
        label->setObjectName("dockTitle");
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        headerLayout->addWidget(label, 1);
        const auto addButton = [header, headerLayout](Icon buttonIcon, const QString& caption) {
            auto* button = new QToolButton(header);
            button->setIcon(icon(buttonIcon));
            button->setIconSize(QSize(14, 14));
            button->setToolTip(caption);
            button->setAccessibleName(caption);
            headerLayout->addWidget(button);
            return button;
        };
        auto* toggleFloat = addButton(Icon::Float, tr("Float or dock panel"));
        connect(toggleFloat, &QToolButton::clicked, panel, [panel] { panel->setFloating(!panel->isFloating()); });
        auto* closePanel = addButton(Icon::Close, tr("Hide panel"));
        connect(closePanel, &QToolButton::clicked, panel, &QDockWidget::hide);
        panel->setTitleBarWidget(header);

        auto* body = new QWidget(panel);
        body->setObjectName("panelBody");
        auto* layout = new QVBoxLayout(body);
        layout->setContentsMargins(1, 1, 1, 1);
        layout->addWidget(content);
        panel->setWidget(body);
        addDockWidget(area, panel);
        connect(panel, &QDockWidget::topLevelChanged, this, &Window::updateDockHeaders);
        connect(panel, &QDockWidget::dockLocationChanged, this, &Window::updateDockHeaders);
        return panel;
    };

    explorer_ = new QTreeWidget(this);
    explorer_->setObjectName("projectExplorer");
    explorer_->setHeaderHidden(true);
    explorer_->setMinimumWidth(180);
    explorer_->setIndentation(18);
    explorer_->setIconSize(QSize(16, 16));
    explorerDock_ = dock(tr("Project Explorer"), "projectDock", Icon::Folder, explorer_, Qt::LeftDockWidgetArea);
    connect(explorer_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        const auto path = item->data(0, Qt::UserRole).toString();
        if (path.isEmpty())
            return;
        if (item->data(0, Qt::UserRole + 1).toBool())
            previewAsset(path);
        else
            openSheet(path);
    });
    explorer_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(explorer_, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        auto* item = explorer_->itemAt(position);
        if (!item || debugging_)
            return;
        const auto asset = item->data(0, Qt::UserRole + 1).toBool();
        const auto relative = item->data(0, Qt::UserRole + 2).toString().toStdString();
        if (relative.empty())
            return;
        QMenu menu(this);
        auto* remove = menu.addAction(asset ? tr("Unregister Asset") : tr("Remove Project Import"));
        if (menu.exec(explorer_->viewport()->mapToGlobal(position)) != remove)
            return;
        auto updated = project_;
        std::erase(asset ? updated.assets : updated.imports, relative);
        if (const auto result = storage::write(projectPath_, updated); !result) {
            diagnosticFor("FL106", result.error());
            return;
        }
        project_ = std::move(updated);
        updateExplorer();
        updateProperties();
    });

    auto* propertiesPanel = new QWidget(this);
    buildProperties(propertiesPanel);
    auto* propertiesScroll = new QScrollArea(this);
    propertiesScroll->setFrameShape(QFrame::NoFrame);
    propertiesScroll->setWidgetResizable(true);
    propertiesScroll->setMinimumWidth(275);
    propertiesScroll->setWidget(propertiesPanel);
    propertiesDock_ = dock(tr("Properties"), "propertiesDock", Icon::Settings, propertiesScroll, Qt::RightDockWidgetArea);

    auto* libraryPanel = new QWidget(this);
    auto* libraryLayout = new QVBoxLayout(libraryPanel);
    libraryLayout->setContentsMargins(7, 7, 7, 7);
    librarySearch_ = new QLineEdit(libraryPanel);
    librarySearch_->setObjectName("librarySearch");
    librarySearch_->setPlaceholderText(tr("Search blocks"));
    librarySearch_->setClearButtonEnabled(true);
    libraryLayout->addWidget(librarySearch_);
    library_ = new LibraryTree(libraryPanel);
    library_->setDragDropMode(QAbstractItemView::DragOnly);
    library_->setObjectName("blockLibrary");
    library_->setHeaderHidden(true);
    library_->setIndentation(17);
    library_->setIconSize(QSize(16, 16));
    QHash<QString, QTreeWidgetItem*> categories;
    QHash<QString, QTreeWidgetItem*> standardSections;
    const auto addBranch = [this](const QString& title, QTreeWidgetItem* parent) {
        auto* branch = parent ? new QTreeWidgetItem(parent, {title}) : new QTreeWidgetItem(library_, {title});
        auto heading = branch->font(0);
        heading.setBold(true);
        branch->setFont(0, heading);
        branch->setFlags(branch->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));
        return branch;
    };
    const auto categoryFor = [&](const QString& title, bool standard) {
        auto& branches = standard ? standardSections : categories;
        auto*& branch = branches[title];
        if (!branch) {
            QTreeWidgetItem* parent = nullptr;
            if (standard) {
                auto*& library = categories[tr("Standard Library")];
                if (!library)
                    library = addBranch(tr("Standard Library"), nullptr);
                parent = library;
            }
            branch = addBranch(title, parent);
            branch->setExpanded(title == tr("Variables") || title == tr("Events") || title == tr("Conditions"));
        }
        return branch;
    };
    for (const auto& entry : libraryBlocks()) {
        auto* leaf = new QTreeWidgetItem(categoryFor(tr(entry.category), entry.standard), {tr(entry.title)});
        leaf->setIcon(0, icon(entry.glyph));
        leaf->setData(0, Qt::UserRole, static_cast<int>(entry.kind));
    }
    for (const auto& builtin : builtins) {
        const auto name = QString::fromUtf8(builtin.name);
        auto* leaf = new QTreeWidgetItem(categoryFor(builtinCategory(builtin.name), true), {name});
        leaf->setIcon(0, icon(Icon::File));
        leaf->setData(0, Qt::UserRole + 2, name);
    }
    libraryLayout->addWidget(library_);
    insertBlock_ = new QPushButton(tr("Insert Block"), libraryPanel);
    insertBlock_->setObjectName("insertBlock");
    insertBlock_->setEnabled(false);
    libraryLayout->addWidget(insertBlock_);
    auto* libraryDock = dock(tr("Block Library"), "libraryDock", Icon::Panels, libraryPanel, Qt::RightDockWidgetArea);
    tabifyDockWidget(propertiesDock_, libraryDock);
    propertiesDock_->raise();
    connect(insertBlock_, &QPushButton::clicked, this, &Window::insertLibrarySelection);
    connect(library_, &QTreeWidget::itemActivated, this, [this] { insertLibrarySelection(); });
    connect(library_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        insertBlock_->setEnabled(!debugging_ && currentSheet() && item && !item->isDisabled() &&
            !entryToken(item).isEmpty());
    });
    connect(librarySearch_, &QLineEdit::textChanged, this, [this] { refreshLibrary(); });

    auto* outputPanel = new QWidget(this);
    auto* outputLayout = new QHBoxLayout(outputPanel);
    outputLayout->setContentsMargins(7, 7, 7, 7);
    outputLayout->setSpacing(8);
    auto* outputRail = new QVBoxLayout;
    auto* actions = new QHBoxLayout;
    actions->setSpacing(5);
    outputRail->addLayout(actions);
    outputRail->addStretch();
    const auto outputButton = [outputPanel, actions](const QString& title, Icon glyph) {
        auto* button = new QPushButton(icon(glyph), title, outputPanel);
        actions->addWidget(button);
        return button;
    };
    auto* clear = outputButton(tr("Clear"), Icon::Close);
    auto* saveLog = outputButton(tr("Save Log"), Icon::Save);
    auto* copy = outputButton(tr("Copy"), Icon::Copy);
    outputLayout->addLayout(outputRail);
    output_ = new QPlainTextEdit(outputPanel);
    output_->setObjectName("applicationOutput");
    output_->setReadOnly(true);
    auto logFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    logFont.setPixelSize(13);
    output_->setFont(logFont);
    auto* outputBody = new QVBoxLayout;
    outputBody->setContentsMargins(0, 0, 0, 0);
    outputBody->addWidget(output_, 1);
    consoleInputRow_ = new QWidget(outputPanel);
    auto* consoleRow = new QHBoxLayout(consoleInputRow_);
    consoleRow->setContentsMargins(0, 0, 0, 0);
    consoleInput_ = new QLineEdit(consoleInputRow_);
    consoleInput_->setObjectName("consoleInput");
    consoleInput_->setPlaceholderText(tr("Enter console input"));
    auto* sendLine = new QPushButton(tr("Send"), consoleInputRow_);
    auto* endInput = new QPushButton(tr("End Input"), consoleInputRow_);
    endInput->setObjectName("consoleEndInput");
    consoleRow->addWidget(consoleInput_, 1);
    consoleRow->addWidget(sendLine);
    consoleRow->addWidget(endInput);
    consoleInputRow_->hide();
    outputBody->addWidget(consoleInputRow_);
    outputLayout->addLayout(outputBody, 1);
    connect(consoleInput_, &QLineEdit::returnPressed, this, [this] { replyConsoleInput(false); });
    connect(sendLine, &QPushButton::clicked, this, [this] { replyConsoleInput(false); });
    connect(endInput, &QPushButton::clicked, this, [this] { replyConsoleInput(true); });
    connect(clear, &QPushButton::clicked, output_, &QPlainTextEdit::clear);
    connect(copy, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(output_->toPlainText());
        showStatus(tr("Output copied."));
    });
    connect(saveLog, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, tr("Save Output Log"), "output.log",
            tr("Log Files (*.log);;All Files (*)"));
        if (path.isEmpty())
            return;
        if (const auto result = storage::writeBytes(path, output_->toPlainText().toUtf8()); !result)
            showStatus(tr("Could not save the output log. %1").arg(result.error()));
        else
            showStatus(tr("Output log saved."));
    });
    for (auto* button : {clear, copy, saveLog}) {
        button->setEnabled(false);
        connect(output_, &QPlainTextEdit::textChanged, button, [this, button] {
            button->setEnabled(!output_->document()->isEmpty());
        });
    }
    outputDock_ = dock(tr("Output"), "outputDock", Icon::Output, outputPanel, Qt::BottomDockWidgetArea);
    debugger_ = new DebuggerPanel(this);
    watchesDock_ = dock(tr("Watch"), "watchesDock", Icon::Inspect, debugger_->watchPanel(), Qt::BottomDockWidgetArea);
    splitDockWidget(outputDock_, watchesDock_, Qt::Horizontal);

    problems_ = new QListWidget(this);
    problems_->setObjectName("problems");
    problemsDock_ = dock(tr("Problems"), "problemsDock", Icon::Warning, problems_, Qt::BottomDockWidgetArea);
    tabifyDockWidget(outputDock_, problemsDock_);
    debuggerDock_ = dock(tr("Debugger"), "debuggerDock", Icon::Inspect, debugger_, Qt::BottomDockWidgetArea);
    tabifyDockWidget(outputDock_, debuggerDock_);
    profileResults_ = new QTreeWidget(this);
    profileResults_->setObjectName("profileResults");
    profileResults_->setHeaderLabels({tr("Routine"), tr("Calls"), tr("Total (ms)"), tr("Self (ms)")});
    profileResults_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1; column < profileResults_->columnCount(); ++column)
        profileResults_->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    profileResults_->setRootIsDecorated(false);
    profilerDock_ = dock(tr("Profiler"), "profilerDock", Icon::Inspect, profileResults_, Qt::BottomDockWidgetArea);
    tabifyDockWidget(outputDock_, profilerDock_);
    outputDock_->raise();
    connect(debugger_, &DebuggerPanel::frameSelected, this, &Window::showSource);
    connect(debugger_, &DebuggerPanel::watchesChanged, this, &Window::saveDebuggerSettings);
    connect(problems_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        showSource(item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString());
    });

    connect(this, &QMainWindow::tabifiedDockWidgetActivated, this, &Window::updateDockHeaders);
    updateDockHeaders();
}

void Window::updateDockHeaders()
{
    for (auto* dock : findChildren<QDockWidget*>()) {
        if (auto* title = dynamic_cast<DockHeader*>(dock->titleBarWidget()))
            title->setCompact(!dock->isFloating() && !tabifiedDockWidgets(dock).isEmpty());
    }
}

void Window::sizeDefaultDocks()
{
    resizeDocks({explorerDock_, propertiesDock_},
                {qMax(190, width() * 16 / 100), qMax(275, width() * 22 / 100)}, Qt::Horizontal);
    resizeDocks({outputDock_}, {qMax(158, height() * 21 / 100)}, Qt::Vertical);
    resizeDocks({outputDock_, watchesDock_}, {width() * 72 / 100, width() * 28 / 100}, Qt::Horizontal);
}

void Window::buildActions()
{
    auto* chrome = new QWidget(this);
    chrome->setObjectName("studioMenuChrome");
    auto* chromeLayout = new QHBoxLayout(chrome);
    chromeLayout->setContentsMargins(0, 0, 0, 0);
    chromeLayout->setSpacing(0);
    auto* identity = new QWidget(chrome);
    identity->setFixedWidth(292);
    auto* identityLayout = new QHBoxLayout(identity);
    identityLayout->setContentsMargins(6, 0, 0, 0);
    identityLayout->setSpacing(5);
    auto* logo = new QLabel(identity);
    logo->setPixmap(icon(Icon::Brand).pixmap(21, 21));
    identityLayout->addWidget(logo);
    brand_ = new QLabel(tr("FlowLang Studio"), identity);
    brand_->setObjectName("studioBrand");
    identityLayout->addWidget(brand_);
    auto* studioMenu = new QMenuBar(chrome);
    studioMenu->setNativeMenuBar(false);
    chromeLayout->addWidget(identity);
    chromeLayout->addWidget(studioMenu, 1);
    setMenuWidget(chrome);

    auto* toolbar = addToolBar(tr("Main Toolbar"));
    toolbar->setObjectName("mainToolbar");
    toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toolbar->setMovable(false);
    toolbar->setIconSize(QSize(19, 19));
    const auto add = [this, toolbar](QMenu* menu, const QString& label, const QString& id,
                                    QKeySequence shortcut, auto operation, Icon glyph) {
        auto* action = new QAction(icon(glyph), label, this);
        action->setObjectName(id);
        action->setShortcut(std::move(shortcut));
        connect(action, &QAction::triggered, this, operation);
        menu->addAction(action);
        toolbar->addAction(action);
        return action;
    };

    auto* file = studioMenu->addMenu(tr("&File"));
    add(file, tr("New Project"), "newProject", QKeySequence::New, &Window::newProject, Icon::File)->setIconText(tr("New"));
    add(file, tr("Open Project"), "openProject", QKeySequence::Open, &Window::openProject, Icon::Folder)->setIconText(tr("Open"));
    newSheetAction_ = file->addAction(icon(Icon::File), tr("New Event Sheet"), this, [this] { newSheet(SheetKind::Flow); });
    newTypesAction_ = file->addAction(icon(Icon::Panels), tr("New Types Sheet"), this, [this] { newSheet(SheetKind::Types); });
    newModuleAction_ = file->addAction(icon(Icon::Panels), tr("New Module"), this, [this] { newSheet(SheetKind::Module); });
    importModuleAction_ = file->addAction(tr("Import Module…"), this, [this] { importModule(); });
    dependencyAction_ = file->addAction(tr("Add Dependency to Module…"), this, [this] { importModule(true); });
    newTypesAction_->setObjectName("newTypesSheet");
    newSheetAction_->setObjectName("newSheet");
    auto* newSheetButton = new QToolButton(tabs_);
    newSheetButton->setIcon(icon(Icon::Add));
    newSheetButton->setIconSize(QSize(16, 16));
    newSheetButton->setToolTip(tr("New Source Sheet"));
    newSheetButton->setAccessibleName(newSheetButton->toolTip());
    newSheetButton->setFixedSize(32, 32);
    auto* sheetKinds = new QMenu(newSheetButton);
    sheetKinds->addAction(newSheetAction_);
    sheetKinds->addAction(newTypesAction_);
    sheetKinds->addAction(newModuleAction_);
    sheetKinds->addAction(importModuleAction_);
    newSheetButton->setMenu(sheetKinds);
    newSheetButton->setPopupMode(QToolButton::InstantPopup);
    connect(newSheetAction_, &QAction::changed, newSheetButton, [this, newSheetButton] {
        newSheetButton->setEnabled(newSheetAction_->isEnabled());
    });
    tabs_->setCornerWidget(newSheetButton, Qt::TopRightCorner);
    saveAction_ = add(file, tr("Save"), "saveSheet", QKeySequence::Save, [this] {
        commitProperties();
        if (auto* sheet = currentSheet(); sheet && sheet->save())
            showStatus(tr("Saved %1.").arg(QFileInfo(sheet->path()).fileName()));
    }, Icon::Save);
    saveAllAction_ = file->addAction(tr("Save All"), this, [this] { saveAll(); });
    saveAllAction_->setShortcut(QKeySequence("Ctrl+Shift+S"));
    file->addAction(tr("Close Sheet"), QKeySequence::Close, this, [this] { closeSheet(tabs_->currentIndex()); });
    file->addSeparator();
    file->addAction(tr("Quit"), QKeySequence::Quit, this, &Window::close);
    toolbar->addSeparator();

    auto* edit = studioMenu->addMenu(tr("&Edit"));
    auto* undo = histories_.createUndoAction(this, tr("Undo"));
    auto* redo = histories_.createRedoAction(this, tr("Redo"));
    undo->setObjectName("undo");
    redo->setObjectName("redo");
    undo->setShortcuts(QKeySequence::Undo);
    redo->setShortcuts(QKeySequence::Redo);
    undo->setIcon(icon(Icon::Undo));
    redo->setIcon(icon(Icon::Redo));
    undo->setIconText(tr("Undo"));
    redo->setIconText(tr("Redo"));
    edit->addActions({undo, redo});
    toolbar->addActions({undo, redo});
    edit->addSeparator();
    const auto editBlocks = [this, edit](const QString& title, const QString& id, auto operation, QKeySequence key = {}) {
        auto* action = edit->addAction(title, key, this, [this, operation] {
            if (auto* sheet = currentSheet())
                (sheet->*operation)();
        });
        action->setObjectName(id);
    };
    editBlocks(tr("Cut Blocks"), "cutBlocks", &Sheet::cutBlocks, QKeySequence::Cut);
    editBlocks(tr("Copy Blocks"), "copyBlocks", &Sheet::copyBlocks, QKeySequence::Copy);
    editBlocks(tr("Paste Blocks"), "pasteBlocks", &Sheet::pasteBlocks, QKeySequence::Paste);
    editBlocks(tr("Duplicate Blocks"), "duplicateBlocks", &Sheet::duplicateBlocks, QKeySequence("Ctrl+D"));
    deleteAction_ = edit->addAction(tr("Delete Block"), this, [this] {
        if (auto* sheet = currentSheet())
            sheet->removeBlock();
    });
    moveUpAction_ = edit->addAction(tr("Move Block Up"), this, [this] {
        if (auto* sheet = currentSheet())
            sheet->moveBlock(-1);
    });
    moveDownAction_ = edit->addAction(tr("Move Block Down"), this, [this] {
        if (auto* sheet = currentSheet())
            sheet->moveBlock(1);
    });
    toolbar->addSeparator();

    auto* application = studioMenu->addMenu(tr("&Application"));
    runAction_ = add(application, tr("Run"), "runProject", QKeySequence("F5"), &Window::run, Icon::Run);
    profileAction_ = application->addAction(tr("Profile Run"), this, [this] { startRun(false, true); });
    profileAction_->setObjectName("profileProject");
    stopAction_ = add(application, tr("Stop"), "stopProject", {}, [this] {
        runner_.kill();
    }, Icon::Stop);
    buildAction_ = add(application, tr("Build"), "buildProject", {}, &Window::build, Icon::Build);
    publishAction_ = add(application, tr("Publish"), "publishProject", {}, &Window::publish, Icon::Publish);

    auto* debug = studioMenu->addMenu(tr("&Debug"));
    debugAction_ = add(debug, tr("Debug"), "debugProject", QKeySequence("F6"),
        [this] { startRun(true); }, Icon::Inspect);
    const auto command = [this, debug](const QString& title, const char* id, const char* command,
                                      const QKeySequence& shortcut = {}) {
        auto* action = debug->addAction(title, shortcut, this, [this, command] {
            debuggerCommand(QString::fromLatin1(command));
        });
        action->setObjectName(QString::fromLatin1(id));
        return action;
    };
    continueAction_ = command(tr("Continue"), "debugContinue", "continue");
    pauseAction_ = command(tr("Pause"), "debugPause", "pause");
    stepOverAction_ = command(tr("Step Over"), "debugStepOver", "over", QKeySequence("F10"));
    stepIntoAction_ = command(tr("Step Into"), "debugStepInto", "into", QKeySequence("F11"));
    stepOutAction_ = command(tr("Step Out"), "debugStepOut", "out", QKeySequence("Shift+F11"));
    debug->addAction(stopAction_);
    debugger_->setControls({continueAction_, pauseAction_, stepOverAction_, stepIntoAction_, stepOutAction_, stopAction_});
    stopAction_->setShortcut(QKeySequence("Shift+F5"));
    debug->addSeparator();
    breakpointAction_ = debug->addAction(tr("Toggle Breakpoint"), QKeySequence("F9"), this, [this] {
        if (auto* sheet = currentSheet())
            sheet->toggleBreakpoint(text(sheet->selectedId()));
    });
    breakpointAction_->setObjectName("toggleBreakpoint");

    auto* view = studioMenu->addMenu(tr("&View"));
    for (auto* dock : findChildren<QDockWidget*>())
        view->addAction(dock->toggleViewAction());
    view->addSeparator();
    view->addAction(tr("Reset Workspace Layout"), this, &Window::resetLayout);
    auto* tools = studioMenu->addMenu(tr("&Tools"));
    tools->addAction(tr("Register Project Asset…"), this, &Window::registerAsset);
    toolbar->addSeparator();
    auto* spacer = new QWidget(toolbar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolbar->addWidget(spacer);
    auto* targetLabel = new QLabel(tr("Publish target"), toolbar);
    targetLabel->setObjectName("targetLabel");
    toolbar->addWidget(targetLabel);
    publishTarget_ = new InspectorCombo(toolbar);
    publishTarget_->setObjectName("targetValue");
    publishTarget_->setAccessibleName(tr("Publish target"));
    publishTarget_->setToolTip(tr("Run and Debug use this computer. Publish uses the selected target."));
    for (const auto& target : publishTargets())
        publishTarget_->addItem(QString::fromUtf8(target.label), QString::fromUtf8(target.id));
    if (const auto* host = hostPublishTarget())
        publishTarget_->setCurrentIndex(publishTarget_->findData(QString::fromUtf8(host->id)));
    toolbar->addWidget(publishTarget_);
    toolbar->addSeparator();
    auto* explorerToggle = explorerDock_->toggleViewAction();
    explorerToggle->setIcon(icon(Icon::Panels));
    toolbar->addAction(explorerToggle);
    if (auto* button = qobject_cast<QToolButton*>(toolbar->widgetForAction(explorerToggle)))
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    auto* outputToggle = outputDock_->toggleViewAction();
    outputToggle->setIcon(icon(Icon::Output));
    toolbar->addAction(outputToggle);
    if (auto* button = qobject_cast<QToolButton*>(toolbar->widgetForAction(outputToggle)))
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    auto* settingsAction = add(tools, tr("Settings"), "settings", QKeySequence::Preferences,
                               &Window::settings, Icon::Settings);
    if (auto* button = qobject_cast<QToolButton*>(toolbar->widgetForAction(settingsAction)))
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);

    auto* help = studioMenu->addMenu(tr("&Help"));
    help->addAction(tr("About FlowLang Studio"), this, [this] {
        QMessageBox::about(this, tr("FlowLang Studio"), tr("FlowLang Studio %1").arg(FLOWLANG_VERSION));
    });
}

void Window::refreshLibrary()
{
    if (!library_)
        return;
    const QSignalBlocker block(library_);
    const auto selected = library_->currentItem() ? library_->currentItem()->data(0, Qt::UserRole + 1).toString() : QString{};
    if (projectCalls_) {
        delete projectCalls_;
        projectCalls_ = nullptr;
    }
    if (!calls_.empty()) {
        projectCalls_ = new QTreeWidgetItem(library_, {tr("Project Functions and Methods")});
        projectCalls_->setFlags(projectCalls_->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));
        projectCalls_->setExpanded(true);
        QHash<QString, QTreeWidgetItem*> modules;
        for (const auto& call : calls_) {
            auto* branch = projectCalls_;
            if (const auto split = call.target.find('.'); call.signature.owner.empty() && split != call.target.npos) {
                const auto module = text(call.target.substr(0, split));
                auto*& group = modules[module];
                if (!group) {
                    group = new QTreeWidgetItem(projectCalls_, {module});
                    group->setIcon(0, icon(Icon::Panels));
                    group->setFlags(group->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));
                    group->setExpanded(true);
                }
                branch = group;
            }
            auto* leaf = new QTreeWidgetItem(branch, {text(call.target)});
            leaf->setIcon(0, icon(Icon::File));
            leaf->setData(0, Qt::UserRole + 1, text(call.target));
            QStringList signature;
            for (const auto& parameter : call.signature.parameters)
                signature.push_back(QStringLiteral("%1: %2").arg(text(parameter.name), QString::fromUtf8(typeName(parameter.type))));
            leaf->setToolTip(0, QStringLiteral("%1(%2) → %3").arg(text(call.target), signature.join(", "),
                QString::fromUtf8(typeName(call.signature.result))));
            if (text(call.target) == selected)
                library_->setCurrentItem(leaf);
        }
    }
    const auto filter = librarySearch_->text().trimmed();
    const auto* sheet = currentSheet();
    const bool types = sheet && sheet->document().kind == SheetKind::Types;
    const bool module = sheet && sheet->document().kind == SheetKind::Module;
    const auto updateBranch = [&](const auto& self, QTreeWidgetItem* item, bool ancestorMatches) -> bool {
        const bool titleMatches = ancestorMatches || item->text(0).contains(filter, Qt::CaseInsensitive);
        bool visible = titleMatches;
        for (int row = 0; row < item->childCount(); ++row)
            visible |= self(self, item->child(row), titleMatches);
        item->setHidden(!visible);
        if (visible && !filter.isEmpty() && item->childCount())
            item->setExpanded(true);
        if (const auto entry = item->data(0, Qt::UserRole); entry.isValid()) {
            const auto kind = static_cast<BlockKind>(entry.toInt());
            const bool definition = kind == BlockKind::Struct || kind == BlockKind::ValueStruct ||
                kind == BlockKind::Enum || kind == BlockKind::Method;
            item->setDisabled(!sheet || (definition && !types && !module) || (kind == BlockKind::Method && symbols_.records.empty()) ||
                (types && (kind == BlockKind::Start || kind == BlockKind::Global || kind == BlockKind::Function ||
                           kind == BlockKind::Group)) || (module && (kind == BlockKind::Start || kind == BlockKind::Group)));
        }
        return visible;
    };
    for (int row = 0; row < library_->topLevelItemCount(); ++row)
        updateBranch(updateBranch, library_->topLevelItem(row), filter.isEmpty());
    const auto* active = library_->currentItem();
    insertBlock_->setEnabled(!debugging_ && currentSheet() && active && !active->isDisabled() && !active->isHidden() &&
        !entryToken(active).isEmpty());
}

void Window::insertLibrarySelection()
{
    if (auto* sheet = currentSheet(); sheet) {
        const auto token = entryToken(library_->currentItem());
        if (!token.isEmpty())
            sheet->insertLibrary(token);
    }
}

std::optional<LibraryEntry> Window::libraryEntry(const Sheet& sheet, QStringView token, std::string_view destination,
                                                bool configure)
{
    const auto* target = findBlock(sheet.document(), destination);
    SheetSymbols scope;
    if (configure) {
        const auto sources = sourceDocuments();
        const auto& document = sheet.document();
        scope = symbolsAt(sources ? std::span<const Document>(*sources) : std::span(&document, 1), document.id, destination);
    }
    if (token.startsWith(u"standard:")) {
        const auto name = token.sliced(9).toString().toStdString();
        if (const auto* builtin = findBuiltin(name))
            return LibraryEntry{callBlock(builtinCallable(*builtin))};
        return std::nullopt;
    }
    if (token.startsWith(u"call:")) {
        auto name = token.sliced(5).toString().toStdString();
        if (!configure)
            return LibraryEntry{Invoke{std::move(name), {}}};
        const auto targets = callableTargets(scope);
        if (const auto found = std::ranges::find(targets, name, &Callable::target); found != targets.end())
            return LibraryEntry{callBlock(*found)};
        showStatus(tr("That function or receiver is outside the destination's scope."));
        return std::nullopt;
    }
    if (!token.startsWith(u"builtin:"))
        return std::nullopt;
    bool parsed = false;
    const auto kind = static_cast<BlockKind>(token.sliced(8).toInt(&parsed));
    if (!parsed)
        return std::nullopt;
    if (configure && (((kind == BlockKind::Break || kind == BlockKind::Continue) && !scope.inLoop) ||
                      (kind == BlockKind::Return && !scope.inRoutine))) {
        showStatus(kind == BlockKind::Return ? tr("Place Return inside a function or method.") :
                   tr("Place Break or Continue inside a loop."));
        return std::nullopt;
    }
    if (kind == BlockKind::Condition)
        return LibraryEntry{Compare{"0", Comparison::Equal, "0"}, true};
    auto content = makeBlock(kind);
    if (!content)
        return std::nullopt;
    if (auto* method = std::get_if<Routine>(&*content); method && kind == BlockKind::Method) {
        const auto* owner = target ? std::get_if<Record>(&target->content) : nullptr;
        if (owner)
            method->owner = owner->name;
        else if (target) {
            if (const auto* nearby = std::get_if<Routine>(&target->content))
                method->owner = nearby->owner;
        }
        if (method->owner.empty() && (configure ? !scope.records.empty() : !symbols_.records.empty()))
            method->owner = configure ? scope.records.front().name : symbols_.records.front().name;
        if (method->owner.empty())
            return std::nullopt;
    }
    if (!configure)
        return LibraryEntry{std::move(*content)};
    if (std::holds_alternative<Record>(*content) || std::holds_alternative<Enum>(*content) ||
        std::holds_alternative<Routine>(*content))
        content = editDefinition(this, std::move(*content), scope, kind == BlockKind::Method);
    if (!content)
        return std::nullopt;
    if (kind == BlockKind::HasValue || kind == BlockKind::IsOk) {
        const auto suffix = kind == BlockKind::HasValue ? ".HasValue" : ".IsOk";
        const auto value = std::ranges::find_if(scope.variables, [&](const Parameter& variable) {
            return variable.name.ends_with(suffix);
        });
        if (value != scope.variables.end())
            std::get<Compare>(*content).left = value->name;
    }
    if (auto* variable = std::get_if<SetVariable>(&*content)) {
        const auto preferred = std::ranges::find_if(scope.variables, [variable](const Parameter& candidate) {
            const auto builtin = builtinType(typeName(candidate.type));
            switch (variable->operation) {
            case AssignmentOperation::Toggle: return builtin == Type::Boolean;
            case AssignmentOperation::Set:
            case AssignmentOperation::Reset: return builtin.has_value();
            default: return builtin && isNumeric(*builtin);
            }
        });
        if (preferred != scope.variables.end()) {
            variable->target = preferred->name;
            if (variable->operation == AssignmentOperation::Set)
                variable->value = defaultValue(preferred->type);
        }
    }
    if (auto* update = std::get_if<CollectionUpdate>(&*content)) {
        const auto preferred = std::ranges::find_if(scope.variables, [update](const Parameter& candidate) {
            const auto collection = collectionTypeName(typeName(candidate.type));
            return collection && supportsCollectionOperation(collection->kind, update->operation);
        });
        if (preferred != scope.variables.end()) {
            update->collection = preferred->name;
            const auto collection = collectionTypeName(typeName(preferred->type));
            if (collection->kind == CollectionKind::Dictionary)
                update->index = "\"key\"";
            if (collectionUsesValue(update->operation)) {
                const auto initial = defaultValue(parseType(QString::fromUtf8(collection->element)));
                update->value = initial;
            }
        }
    }
    if (auto* each = std::get_if<ForEach>(&*content)) {
        const auto preferred = std::ranges::find_if(scope.variables, [](const Parameter& candidate) {
            return collectionTypeName(typeName(candidate.type)).has_value();
        });
        if (preferred != scope.variables.end()) {
            each->collection = preferred->name;
            if (collectionTypeName(typeName(preferred->type))->kind == CollectionKind::Dictionary)
                each->index = "key";
        }
    }
    return LibraryEntry{std::move(*content)};
}

void Window::focusInsertedBlock()
{
    propertiesDock_->show();
    propertiesDock_->raise();
    if (callTarget_->isVisible() && !argumentEditors_.empty()) {
        argumentEditors_.front()->lineEdit()->setFocus(Qt::OtherFocusReason);
        argumentEditors_.front()->lineEdit()->selectAll();
        return;
    }
    const auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    auto* field = name_->isVisible() && block && !std::holds_alternative<Repeat>(block->content) &&
        !std::holds_alternative<ForEach>(block->content) ? name_ : value_->isVisible() ? value_ : nullptr;
    if (field) {
        field->setFocus(Qt::OtherFocusReason);
        field->selectAll();
    }
}

void Window::editSelectedDefinition()
{
    auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    if (block && (std::holds_alternative<Record>(block->content) || std::holds_alternative<Routine>(block->content) ||
                  std::holds_alternative<Enum>(block->content)))
        if (auto edited = editDefinition(this, block->content, symbols_))
            sheet->editBlock(std::move(*edited));
}

void Window::goToDefinition()
{
    const auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    const auto* invoke = block ? std::get_if<Invoke>(&block->content) : nullptr;
    if (!invoke)
        return;
    const auto target = std::ranges::find(calls_, invoke->target, &Callable::target);
    if (target != calls_.end())
        showSource(text(target->documentId), text(target->blockId));
}

void Window::buildProperties(QWidget* panel)
{
    auto* inspector = new QVBoxLayout(panel);
    inspector->setContentsMargins(8, 10, 8, 8);
    inspector->setSpacing(8);
    auto* summary = new QHBoxLayout;
    summary->setSpacing(6);
    inspectorIcon_ = new QLabel(panel);
    inspectorIcon_->setFixedSize(20, 20);
    summary->addWidget(inspectorIcon_);
    kind_ = new QLabel(panel);
    kind_->setObjectName("inspectorBlock");
    summary->addWidget(kind_, 1);
    id_ = new QLabel(panel);
    id_->setObjectName("inspectorId");
    id_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    summary->addWidget(id_);
    inspector->addLayout(summary);
    inspectorMeta_ = new QLabel(panel);
    inspectorMeta_->setObjectName("inspectorMeta");
    inspector->addWidget(inspectorMeta_);
    inspectorFields_ = new QWidget(panel);
    auto* group = new QVBoxLayout(inspectorFields_);
    group->setContentsMargins(0, 3, 0, 0);
    group->setSpacing(6);
    inspectorGroupTitle_ = new QLabel(inspectorFields_);
    inspectorGroupTitle_->setObjectName("inspectorGroupTitle");
    group->addWidget(inspectorGroupTitle_);
    properties_ = new QFormLayout;
    properties_->setContentsMargins(8, 0, 2, 0);
    properties_->setHorizontalSpacing(9);
    properties_->setVerticalSpacing(6);
    properties_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    group->addLayout(properties_);
    inspector->addWidget(inspectorFields_);
    const auto section = [&](const QString& title, QWidget*& widget) {
        widget = new QWidget(panel);
        auto* layout = new QVBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(5);
        auto* heading = new QLabel(title, widget);
        heading->setObjectName("inspectorGroupTitle");
        layout->addWidget(heading);
        auto* fields = new QFormLayout;
        fields->setContentsMargins(8, 0, 2, 0);
        fields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        layout->addLayout(fields);
        inspector->addWidget(widget);
        return fields;
    };
    auto* behavior = section(tr("Behavior"), blockBehavior_);
    blockEnabled_ = new QCheckBox(tr("Enabled"), blockBehavior_);
    blockEnabled_->setObjectName("blockEnabled");
    blockInverted_ = new QCheckBox(tr("Invert condition"), blockBehavior_);
    blockInverted_->setObjectName("blockInverted");
    behavior->addRow(blockEnabled_);
    behavior->addRow(blockInverted_);
    auto* details = section(tr("Details"), blockDetails_);
    blockDescription_ = new QLineEdit(blockDetails_);
    blockDescription_->setObjectName("blockDescription");
    blockNotes_ = new QLineEdit(blockDetails_);
    blockNotes_->setObjectName("blockNotes");
    details->addRow(tr("Description"), blockDescription_);
    details->addRow(tr("Notes"), blockNotes_);
    const auto saveDetails = [this] {
        if (auto* sheet = currentSheet(); sheet && !debugging_)
            sheet->editDetails(blockEnabled_->isChecked(), blockInverted_->isChecked(),
                blockDescription_->text().toStdString(), blockNotes_->text().toStdString());
    };
    connect(blockEnabled_, &QCheckBox::clicked, this, saveDetails);
    connect(blockInverted_, &QCheckBox::clicked, this, saveDetails);
    connect(blockDescription_, &QLineEdit::editingFinished, this, saveDetails);
    connect(blockNotes_, &QLineEdit::editingFinished, this, saveDetails);
    inspector->addStretch();
    name_ = new QLineEdit(panel);
    name_->setObjectName("globalName");
    type_ = new InspectorCombo(panel);
    type_->setObjectName("globalType");
    type_->setEditable(true);
    type_->setInsertPolicy(QComboBox::NoInsert);

    operation_ = new InspectorCombo(panel);
    operation_->setObjectName("comparisonOperator");
    for (const auto operation : {Comparison::Equal, Comparison::NotEqual, Comparison::Less,
        Comparison::LessEqual, Comparison::Greater, Comparison::GreaterEqual}) {
        const auto label = comparisonName(operation);
        operation_->addItem(QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size())),
                            static_cast<int>(operation));
    }
    right_ = new ExpressionEdit(panel);
    right_->setObjectName("comparisonRight");
    step_ = new ExpressionEdit(panel);
    step_->setObjectName("forStep");
    valueLabel_ = new QLabel(panel);
    value_ = new ExpressionEdit(panel);
    value_->setObjectName("blockValue");
    valueLabel_->setBuddy(value_);
    properties_->addRow(tr("Name"), name_);
    properties_->addRow(tr("Type"), type_);
    properties_->addRow(valueLabel_, value_);
    properties_->addRow(tr("Operator"), operation_);
    properties_->addRow(tr("Right value"), right_);
    properties_->addRow(tr("Step"), step_);
    callTarget_ = new InspectorCombo(panel);
    callTarget_->setObjectName("callTarget");
    callTarget_->setEditable(true);
    callTarget_->setInsertPolicy(QComboBox::NoInsert);
    properties_->addRow(tr("Callable"), callTarget_);
    argumentPanel_ = new QWidget(panel);
    arguments_ = new QFormLayout(argumentPanel_);
    arguments_->setContentsMargins(0, 0, 0, 0);
    arguments_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    properties_->addRow(argumentPanel_);
    definition_ = new QPushButton(tr("Edit Definition"), panel);
    properties_->addRow(definition_);
    exported_ = new QCheckBox(tr("Export from module"), panel);
    exported_->setObjectName("exportModuleSymbol");
    properties_->addRow(exported_);
    connect(exported_, &QCheckBox::clicked, this, [this](bool checked) {
        if (auto* sheet = currentSheet())
            sheet->setExported(checked);
    });
    goToDefinition_ = new QPushButton(tr("Go to Definition"), panel);
    properties_->addRow(goToDefinition_);
    connect(goToDefinition_, &QPushButton::clicked, this, &Window::goToDefinition);
    connect(definition_, &QPushButton::clicked, this, &Window::editSelectedDefinition);
    connect(callTarget_, &QComboBox::activated, this, &Window::commitProperties);
    connect(callTarget_->lineEdit(), &QLineEdit::editingFinished, this, &Window::commitProperties);
    connect(operation_, &QComboBox::currentIndexChanged, this, &Window::commitProperties);
    connect(right_, &QLineEdit::editingFinished, this, &Window::commitProperties);
    connect(step_, &QLineEdit::editingFinished, this, &Window::commitProperties);
    connect(name_, &QLineEdit::editingFinished, this, &Window::commitProperties);
    connect(type_, &QComboBox::activated, this, &Window::commitProperties);
    connect(type_->lineEdit(), &QLineEdit::editingFinished, this, &Window::commitProperties);
    connect(value_, &QLineEdit::editingFinished, this, &Window::commitProperties);
    updateProperties();
}

void Window::updateInvocation(const Invoke* call)
{
    properties_->setRowVisible(callTarget_, call != nullptr);
    properties_->setRowVisible(argumentPanel_, call != nullptr);
    if (!call)
        return;

    QStringList names;
    for (const auto& item : calls_)
        names.push_back(text(item.target));
    for (const auto& builtin : builtins)
        names.push_back(QString::fromUtf8(builtin.name));
    updateChoices(*callTarget_, names, text(call->target));

    const auto resolved = std::ranges::find(calls_, call->target, &Callable::target);
    std::vector<Parameter> parameters;
    if (resolved != calls_.end())
        parameters = resolved->signature.parameters;
    else if (const auto* builtin = findBuiltin(call->target))
        parameters = builtinCallable(*builtin).signature.parameters;
    while (parameters.size() < call->arguments.size())
        parameters.push_back({{}, Type::Void});

    if (argumentTarget_ != call->target || argumentParameters_ != parameters) {
        while (arguments_->rowCount()) {
            const auto row = arguments_->takeRow(0);
            for (auto* item : {row.labelItem, row.fieldItem}) {
                if (item) {
                    item->widget()->hide();
                    item->widget()->deleteLater();
                    delete item;
                }
            }
        }
        argumentEditors_.clear();
        argumentTarget_ = call->target;
        argumentParameters_ = parameters;
        for (std::size_t index = 0; index < parameters.size(); ++index) {
            auto* field = new InspectorCombo(argumentPanel_);
            field->setObjectName(QStringLiteral("callArgument%1").arg(index));
            field->setEditable(true);
            field->setLineEdit(new ExpressionEdit(field));
            field->setCompleter(nullptr);
            field->setInsertPolicy(QComboBox::NoInsert);
            field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            const auto& parameter = parameters[index];
            const auto label = parameter.name.empty() ? tr("Argument %1").arg(index + 1) :
                QStringLiteral("%1 (%2)").arg(text(parameter.name), QString::fromUtf8(typeName(parameter.type)));
            arguments_->addRow(label, field);
            connect(field, &QComboBox::activated, this, &Window::commitProperties);
            connect(field->lineEdit(), &QLineEdit::editingFinished, this, &Window::commitProperties);
            argumentEditors_.push_back(field);
        }
    }
    for (std::size_t index = 0; index < argumentEditors_.size(); ++index) {
        const auto& parameter = parameters[index];
        auto options = choicesFor(symbols_, parameter.name.empty() ? nullptr : &parameter.type);
        const auto value = index < call->arguments.size() ? text(call->arguments[index]) : QString{};
        updateChoices(*argumentEditors_[index], options, value);
        static_cast<ExpressionEdit*>(argumentEditors_[index]->lineEdit())->setChoices(options, argumentCompletions_);
    }
}

void Window::updateProperties()
{
    auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    if (sheet) {
        const auto sources = sourceDocuments();
        const auto& document = sheet->document();
        const auto id = block ? block->id : std::string{};
        symbols_ = symbolsAt(sources ? std::span<const Document>(*sources) : std::span(&document, 1), document.id, id);
    } else {
        symbols_ = {};
    }
    calls_ = callableTargets(symbols_);
    refreshLibrary();

    const QSignalBlocker typeSignals(type_);
    const QSignalBlocker operationSignals(operation_);
    const QSignalBlocker rightSignals(right_);
    const QSignalBlocker stepSignals(step_);
    const QSignalBlocker valueSignals(value_);
    const QSignalBlocker nameSignals(name_);
    const auto* global = block ? std::get_if<Global>(&block->content) : nullptr;
    const auto* local = block ? std::get_if<Local>(&block->content) : nullptr;
    const auto* declaration = local ? &local->declaration : global;
    const auto* comment = block ? std::get_if<Comment>(&block->content) : nullptr;
    const auto* print = block ? std::get_if<ConsolePrint>(&block->content) : nullptr;
    const auto* comparison = block ? std::get_if<Compare>(&block->content) : nullptr;
    const auto* assignment = block ? std::get_if<SetGlobal>(&block->content) : nullptr;
    const auto* update = block ? std::get_if<SetVariable>(&block->content) : nullptr;
    const auto* repeat = block ? std::get_if<Repeat>(&block->content) : nullptr;
    const auto* counted = block ? std::get_if<ForRange>(&block->content) : nullptr;
    const auto* whileLoop = block ? std::get_if<While>(&block->content) : nullptr;
    const auto* each = block ? std::get_if<ForEach>(&block->content) : nullptr;
    const auto* collection = block ? std::get_if<CollectionUpdate>(&block->content) : nullptr;
    const auto* enumeration = block ? std::get_if<Enum>(&block->content) : nullptr;
    const bool collectionIndex = collection && (collection->operation == CollectionOperation::Set ||
        collection->operation == CollectionOperation::Remove);
    const bool collectionValue = collection && collectionUsesValue(collection->operation);
    const auto* section = block ? std::get_if<Group>(&block->content) : nullptr;
    const auto* routine = block ? std::get_if<Routine>(&block->content) : nullptr;
    const auto* record = block ? std::get_if<Record>(&block->content) : nullptr;
    const auto* call = block ? std::get_if<Invoke>(&block->content) : nullptr;
    const auto* ret = block ? std::get_if<Return>(&block->content) : nullptr;
    const auto* elseIf = block ? std::get_if<ElseIf>(&block->content) : nullptr;
    const auto callSignature = call ? std::ranges::find(calls_, call->target, &Callable::target) : calls_.end();
    const auto* builtin = call ? findBuiltin(call->target) : nullptr;
    const bool storeResult = call && ((builtin && builtin->result != "void") || (callSignature != calls_.end() && callSignature->signature.result != DeclaredType{Type::Void}) ||
                                      !call->destination.empty());
    const bool updateValue = update && update->operation != AssignmentOperation::Toggle && update->operation != AssignmentOperation::Reset;
    const bool valueVisible = declaration || comment || print || comparison || assignment || updateValue ||
        repeat || whileLoop || each || collectionValue || ret || elseIf || counted;

    properties_->setRowVisible(operation_, comparison != nullptr);
    properties_->setRowVisible(right_, comparison || each || collectionIndex || counted);
    properties_->setRowVisible(step_, counted);
    properties_->setRowVisible(name_, declaration || assignment || update || repeat || each || collection || section || storeResult || counted);
    properties_->setRowVisible(type_, declaration != nullptr);
    properties_->setRowVisible(value_, valueVisible);
    properties_->setRowVisible(definition_, routine || record || enumeration);
    properties_->setRowVisible(exported_, block && sheet->document().kind == SheetKind::Module && canExport(*block));
    exported_->setChecked(block && block->exported);
    properties_->setRowVisible(goToDefinition_, call && callSignature != calls_.end());
    blockBehavior_->setVisible(block && canDisable(*block));
    blockInverted_->setVisible(block && canInvert(*block));
    blockEnabled_->setChecked(block && !block->disabled);
    blockInverted_->setChecked(block && block->inverted);
    blockDetails_->setVisible(block != nullptr);
    blockDescription_->setText(block ? text(block->description) : QString{});
    blockNotes_->setText(block ? text(block->notes) : QString{});
    inspectorFields_->setVisible(valueVisible || update || collection || section || routine || record || enumeration || call);
    inspectorGroupTitle_->setText(call ? tr("Arguments") : comparison ? tr("Expression") : tr("Properties"));
    id_->setVisible(block);
    id_->setText(block ? tr("ID: %1").arg(text(block->id).left(8)) : QString{});
    id_->setToolTip(block ? text(block->id) : QString{});
    inspectorMeta_->setVisible(block);
    inspectorMeta_->setText(comparison ? tr("Condition") : block && isAction(*block) ? tr("Action")
        : global || record || enumeration ? tr("Declaration") : comment ? tr("Comment block") : tr("Event"));
    inspectorIcon_->setPixmap(icon(comparison ? Icon::Compare : print ? Icon::Print : global ? Icon::Globe :
        comment ? Icon::Comment : record || enumeration || collection ? Icon::Panels : repeat || whileLoop || each || counted ? Icon::Redo :
        block ? Icon::Flag : Icon::Settings).pixmap(19, 19));

    const DeclaredType integer = Type::Integer;
    const DeclaredType boolean = Type::Boolean;
    const DeclaredType* expected = declaration ? &declaration->type :
        counted || repeat ? &integer : whileLoop || elseIf ? &boolean : nullptr;
    if (assignment || update) {
        const auto& target = assignment ? assignment->name : update->target;
        const auto binding = std::ranges::find(symbols_.variables, target, &Parameter::name);
        if (binding != symbols_.variables.end())
            expected = &binding->type;
    }
    std::optional<DeclaredType> collectionElement;
    DeclaredType indexType = Type::Integer;
    if (collection) {
        const auto binding = std::ranges::find(symbols_.variables, collection->collection, &Parameter::name);
        if (binding != symbols_.variables.end()) {
            if (const auto type = collectionTypeName(typeName(binding->type))) {
                collectionElement = parseType(QString::fromUtf8(type->element));
                expected = &*collectionElement;
                if (type->kind == CollectionKind::Dictionary)
                    indexType = Type::String;
            }
        }
    }
    std::vector<CallChoices> suggestedCalls;
    const auto addCall = [&](const Callable& call) {
        CallChoices suggestions{text(call.target), {}};
        for (const auto& parameter : call.signature.parameters)
            suggestions.arguments.push_back(choicesFor(symbols_, &parameter.type));
        suggestedCalls.push_back(std::move(suggestions));
    };
    for (const auto& callable : calls_)
        addCall(callable);
    for (const auto& standard : builtins)
        addCall(builtinCallable(standard));
    for (const auto& binding : symbols_.variables) {
        if (const auto type = collectionTypeName(typeName(binding.type))) {
            if (type->kind == CollectionKind::Stack || type->kind == CollectionKind::Queue) {
                const auto name = text(binding.name);
                suggestedCalls.push_back({name + ".Peek", {}});
                suggestedCalls.push_back({name + (type->kind == CollectionKind::Stack ? ".Pop" : ".Dequeue"), {}});
            } else if (type->kind == CollectionKind::Dictionary) {
                const DeclaredType key = Type::String;
                suggestedCalls.push_back({text(binding.name) + ".ContainsKey", {choicesFor(symbols_, &key)}});
            }
        }
    }
    argumentCompletions_ = suggestedCalls;
    QStringList collections;
    for (const auto& binding : symbols_.variables) {
        if (const auto type = collectionTypeName(typeName(binding.type))) {
            if (collection && !supportsCollectionOperation(type->kind, collection->operation))
                continue;
            collections.push_back(text(binding.name));
        }
    }
    static_cast<ExpressionEdit*>(value_)->setChoices(comment ? QStringList{} : each ? collections : choicesFor(symbols_, expected),
        comment ? std::vector<CallChoices>{} : suggestedCalls);
    static_cast<ExpressionEdit*>(right_)->setChoices(each ? QStringList{} : choicesFor(symbols_, collectionIndex ? &indexType : counted ? &integer : nullptr),
        each ? std::vector<CallChoices>{} : std::move(suggestedCalls));
    static_cast<ExpressionEdit*>(step_)->setChoices(choicesFor(symbols_, &integer), argumentCompletions_);
    if (sheet)
        sheet->setInlineChoices(choicesFor(symbols_, expected), argumentCompletions_);
    QStringList variables;
    if (assignment || update)
        for (const auto& item : symbols_.variables)
            variables.push_back(text(item.name));
    if (storeResult) {
        const auto result = builtin ? builtin->result : callSignature != calls_.end() ?
            typeName(callSignature->signature.result) : std::string_view{};
        for (const auto& item : symbols_.variables)
            if (typeName(item.type) == result)
                variables.push_back(text(item.name));
    }
    name_->setPlaceholderText(storeResult ? tr("Optional") : QString{});
    setCompletion(*name_, collection ? collections : variables);

    auto* label = qobject_cast<QLabel*>(properties_->labelForField(name_));
    label->setText(storeResult ? tr("Store result in") : repeat || counted ? tr("Index") : each ? tr("Item name") : collection ? tr("Collection") :
        (assignment || update) ? tr("Target") : tr("Name"));
    qobject_cast<QLabel*>(properties_->labelForField(right_))->setText(counted ? tr("Through") : each ? tr("Index or key name") :
        collectionIndex ? (indexType == DeclaredType{Type::String} ? tr("Key") : tr("Index")) : tr("Right value"));
    value_->setPlaceholderText(expected && typeName(*expected) == "string" ? tr("<empty>") : QString{});
    right_->setPlaceholderText(each ? tr("Optional") : QString{});
    const QSignalBlocker typeTextSignals(type_->lineEdit());
    if (declaration) {
        kind_->setText(local ? tr("Local Variable") : tr("Global Variable"));
        name_->setText(text(declaration->name));
        type_->clear();
        addTypes(*type_, symbols_);
        const auto selectedType = QString::fromUtf8(typeName(declaration->type));
        if (type_->findText(selectedType) < 0)
            type_->addItem(selectedType);
        type_->setCurrentText(selectedType);
        valueLabel_->setText(tr("Initializer"));
        value_->setText(text(declaration->initializer));
    } else if (comment) {
        kind_->setText(tr("Comment"));
        valueLabel_->setText(tr("Text"));
        value_->setText(text(comment->text));
    } else if (print) {
        kind_->setText(tr("Console.Print"));
        valueLabel_->setText(tr("Argument"));
        value_->setText(text(print->argument));
    } else if (comparison) {
        kind_->setText(tr("Compare Values"));
        valueLabel_->setText(tr("Left value"));
        value_->setText(text(comparison->left));
        operation_->setCurrentIndex(operation_->findData(static_cast<int>(comparison->operation)));
        right_->setText(text(comparison->right));
    } else if (elseIf) {
        kind_->setText(tr("Else If"));
        valueLabel_->setText(tr("Condition"));
        value_->setText(text(elseIf->test));
    } else if (block && std::holds_alternative<Else>(block->content)) {
        kind_->setText(tr("Else"));
    } else if (assignment || update) {
        kind_->setText(assignment ? tr("Set Global") : tr("%1 Variable").arg(QString::fromUtf8(assignmentName(update->operation))));
        name_->setText(text(assignment ? assignment->name : update->target));
        valueLabel_->setText(tr("Value"));
        value_->setText(text(assignment ? assignment->value : update->value));
    } else if (repeat) {
        kind_->setText(tr("Repeat"));
        name_->setText(text(repeat->index));
        valueLabel_->setText(tr("Count"));
        value_->setText(text(repeat->count));
    } else if (counted) {
        kind_->setText(tr("For"));
        name_->setText(text(counted->index));
        valueLabel_->setText(tr("From"));
        value_->setText(text(counted->start));
        right_->setText(text(counted->end));
        step_->setText(text(counted->step));
    } else if (whileLoop) {
        kind_->setText(tr("While"));
        valueLabel_->setText(tr("Condition"));
        value_->setText(text(whileLoop->test));
    } else if (each) {
        kind_->setText(tr("For Each"));
        name_->setText(text(each->item));
        valueLabel_->setText(tr("Collection"));
        value_->setText(text(each->collection));
        right_->setText(text(each->index));
    } else if (collection) {
        switch (collection->operation) {
        case CollectionOperation::Append: kind_->setText(tr("Append Item")); break;
        case CollectionOperation::Set: kind_->setText(tr("Set Item")); break;
        case CollectionOperation::Remove: kind_->setText(tr("Remove Item")); break;
        case CollectionOperation::Clear: kind_->setText(tr("Clear Collection")); break;
        case CollectionOperation::Push: kind_->setText(tr("Push to Stack")); break;
        case CollectionOperation::Pop: kind_->setText(tr("Pop from Stack")); break;
        case CollectionOperation::Enqueue: kind_->setText(tr("Enqueue")); break;
        case CollectionOperation::Dequeue: kind_->setText(tr("Dequeue")); break;
        }
        name_->setText(text(collection->collection));
        valueLabel_->setText(tr("Value"));
        value_->setText(text(collection->value));
        right_->setText(text(collection->index));
    } else if (enumeration) {
        kind_->setText(tr("Enum %1").arg(text(enumeration->name)));
    } else if (section) {
        kind_->setText(tr("Group"));
        name_->setText(text(section->name));
    } else if (routine) {
        kind_->setText(routine->owner.empty() ? tr("Function %1").arg(text(routine->name))
                                              : tr("Method %1").arg(text(routine->name)));
    } else if (record) {
        kind_->setText(record->byValue ? tr("Value Struct %1").arg(text(record->name)) : tr("Struct %1").arg(text(record->name)));
    } else if (call) {
        kind_->setText(tr("Call %1").arg(text(call->target)));
        name_->setText(text(call->destination));
    } else if (ret) {
        kind_->setText(tr("Return"));
        valueLabel_->setText(tr("Value"));
        value_->setText(text(ret->value));
    } else if (block && std::holds_alternative<LoopControl>(block->content)) {
        kind_->setText(std::get<LoopControl>(block->content) == LoopControl::Break ? tr("Break") : tr("Continue"));
    } else {
        kind_->setText(block ? tr("On Application Start") : tr("Select a source block."));
    }
    updateInvocation(call);
    if (selectionText_)
        selectionText_->setText(block ? kind_->text() : QString{});
    if (newSheetAction_)
        updateActions();
}

void Window::commitProperties()
{
    if (debugging_)
        return;
    auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    if (!block)
        return;

    auto value = value_->text().toStdString();
    const auto name = name_->text().toStdString();
    const auto* global = std::get_if<Global>(&block->content);
    const auto* local = std::get_if<Local>(&block->content);
    if (global || local) {
        const auto& old = local ? local->declaration : *global;
        auto type = parseType(type_->currentText());
        if (old.type != type && (value == defaultValue(old.type) || (old.type == DeclaredType{Type::String} && value.empty()))) {
            if (const auto collection = collectionTypeName(typeName(type)))
                value = std::string(collectionName(collection->kind)) + "()";
            else
                value = defaultValue(type);
        }
        Global variable{name, std::move(type), std::move(value)};
        if (local)
            sheet->editBlock(Local{std::move(variable)});
        else
            sheet->editBlock(std::move(variable));
    } else if (std::holds_alternative<Comment>(block->content))
        sheet->editBlock(Comment{value});
    else if (std::holds_alternative<ConsolePrint>(block->content))
        sheet->editBlock(ConsolePrint{value});
    else if (std::holds_alternative<Compare>(block->content))
        sheet->editBlock(Compare{value, static_cast<Comparison>(operation_->currentData().toInt()), right_->text().toStdString()});
    else if (std::holds_alternative<SetGlobal>(block->content))
        sheet->editBlock(SetGlobal{name, value});
    else if (const auto* update = std::get_if<SetVariable>(&block->content))
        sheet->editBlock(SetVariable{name, value_->isHidden() ? update->value : value, update->operation});
    else if (std::holds_alternative<Repeat>(block->content))
        sheet->editBlock(Repeat{value, name});
    else if (std::holds_alternative<ForRange>(block->content))
        sheet->editBlock(ForRange{value, right_->text().toStdString(), step_->text().toStdString(), name});
    else if (std::holds_alternative<ElseIf>(block->content))
        sheet->editBlock(ElseIf{value});
    else if (std::holds_alternative<While>(block->content))
        sheet->editBlock(While{value});
    else if (std::holds_alternative<Group>(block->content))
        sheet->editBlock(Group{name});
    else if (std::holds_alternative<ForEach>(block->content))
        sheet->editBlock(ForEach{value, name, right_->text().toStdString()});
    else if (const auto* collection = std::get_if<CollectionUpdate>(&block->content))
        sheet->editBlock(CollectionUpdate{collection->operation, name,
            right_->isHidden() ? collection->index : right_->text().toStdString(),
            value_->isHidden() ? collection->value : value});
    else if (std::holds_alternative<Return>(block->content))
        sheet->editBlock(Return{value});
    else if (const auto* call = std::get_if<Invoke>(&block->content)) {
        const auto target = callTarget_->currentText().toStdString();
        if (target != call->target) {
            const auto selected = std::ranges::find(calls_, target, &Callable::target);
            if (const auto* builtin = findBuiltin(target))
                sheet->editBlock(callBlock(builtinCallable(*builtin)));
            else
                sheet->editBlock(selected == calls_.end() ? Invoke{target, call->arguments} : callBlock(*selected));
        } else {
            Invoke updated{target, {}, name_->isHidden() ? call->destination : name};
            for (const auto* argument : argumentEditors_)
                updated.arguments.push_back(argument->currentText().toStdString());
            sheet->editBlock(std::move(updated));
        }
    }
}

void Window::changeTheme(Theme theme)
{
    theme_ = theme;
    studio::applyTheme(*qApp, theme);
    for (int index = 0; index < tabs_->count(); ++index)
        sheetAt(index)->setTheme(theme);
    for (auto* marker : findChildren<QLabel*>("dockMark")) {
        const auto glyph = static_cast<Icon>(marker->property("glyph").toInt());
        marker->setPixmap(icon(glyph).pixmap(18, 18));
    }
    updateProperties();
    QSettings().setValue("appearance/theme", theme == Theme::Dark ? "dark" : "light");
}

void Window::settings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("FlowLang Studio Settings"));
    auto* form = new QFormLayout(&dialog);
    auto* theme = new InspectorCombo(&dialog);
    theme->setObjectName("themeChoice");
    theme->addItems({tr("Dark"), tr("Light")});
    theme->setCurrentIndex(theme_ == Theme::Dark ? 0 : 1);
    form->addRow(tr("Theme"), theme);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    form->addRow(buttons);
    connect(theme, &QComboBox::currentIndexChanged, this, [this](int index) {
        changeTheme(index == 0 ? Theme::Dark : Theme::Light);
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::accept);
    dialog.exec();
}

void Window::resetLayout()
{
    restoreState(originalLayout_);
    updateDockHeaders();
    sizeDefaultDocks();
}

void Window::newProject()
{
    if (debugging_) {
        showStatus(tr("Stop debugging before switching projects."));
        return;
    }
    if (!confirmSave())
        return;
    auto path = QFileDialog::getSaveFileName(this, tr("Create FlowLang Project"),
        QDir::home().filePath("MyApp.project"), tr("FlowLang Projects (*.project)"));
    if (path.isEmpty())
        return;
    path = withExtension(path, ".project");
    const QFileInfo file(path);
    if (file.exists() || file.isSymLink()) {
        QMessageBox::warning(this, tr("Create Project"), tr("A file already exists at that location."));
        return;
    }
    Project project{storage::newId(), file.completeBaseName().toStdString(), {}};
    if (const auto result = storage::write(path, project); !result) {
        QMessageBox::warning(this, tr("Create Project"), result.error());
        return;
    }
    useProject(path, std::move(project));
}

void Window::openProject()
{
    if (debugging_) {
        showStatus(tr("Stop debugging before switching projects."));
        return;
    }
    if (!confirmSave())
        return;
    const auto path = QFileDialog::getOpenFileName(this, tr("Open FlowLang Project"),
        projectPath_.isEmpty() ? QDir::homePath() : QFileInfo(projectPath_).absolutePath(),
        tr("FlowLang Projects (*.project)"));
    if (path.isEmpty())
        return;
    auto project = storage::readProject(path);
    if (!project) {
        QMessageBox::warning(this, tr("Open Project"), project.error());
        return;
    }
    useProject(path, std::move(*project));
}

void Window::useProject(QString path, Project project)
{
    while (tabs_->count()) {
        auto* sheet = sheetAt(tabs_->count() - 1);
        histories_.removeStack(&sheet->history());
        tabs_->removeTab(tabs_->count() - 1);
        delete sheet;
    }
    projectPath_ = QFileInfo(path).canonicalFilePath();
    project_ = std::move(project);
    loadDebuggerSettings();
    setWindowTitle(tr("FlowLang Studio — %1").arg(text(project_.name)));
    const auto label = brand_->fontMetrics().elidedText(windowTitle(), Qt::ElideRight, 238);
    brand_->setText(label);
    brand_->setToolTip(windowTitle());
    output_->clear();
    problems_->clear();
    profileResults_->clear();
    updateExplorer();
    updateActions();
    showStatus(tr("Opened %1.").arg(text(project_.name)));
    if (!project_.sheets.empty())
        openSheet(sheetPath(project_.sheets.front()));
}

QString Window::sheetPath(const std::string& name) const
{
    return QFileInfo(projectPath_).absoluteDir().filePath(text(name));
}

void Window::newSheet(SheetKind kind)
{
    if (projectPath_.isEmpty())
        return;
    bool accepted = false;
    const auto extension = QString::fromUtf8(sheetExtension(kind));
    const auto suggested = kind == SheetKind::Module ? QStringLiteral("MyModule") :
        kind == SheetKind::Types ? QStringLiteral("types") : QStringLiteral("main");
    auto name = QInputDialog::getText(this, tr("New Source Sheet"), tr("File name"),
        QLineEdit::Normal, suggested + extension, &accepted).trimmed();
    if (!accepted || name.isEmpty())
        return;
    if (!name.endsWith(extension))
        name += extension;
    if (kind == SheetKind::Module) {
        const auto module = QFileInfo(name).completeBaseName().toStdString();
        if (!validIdentifier(module) || QFileInfo(name).fileName() != name) {
            showStatus(tr("Enter a module identifier as the filename, such as Inventory.module."));
            return;
        }
        const auto path = sheetPath(name.toStdString());
        if (const QFileInfo file(path); file.exists() || file.isSymLink()) {
            showStatus(tr("A source file already exists at %1.").arg(path));
            return;
        }
        if (const auto result = storage::write(path, Document{storage::newId(), {}, kind, module}); !result) {
            showStatus(result.error());
            return;
        }
        if (!addProjectImport(path))
            showStatus(tr("Created %1. Import it again after fixing the project imports.").arg(path));
        return;
    }
    Project updated = project_;
    updated.sheets.push_back(name.toStdString());
    if (const auto result = validate(updated); !result) {
        QMessageBox::warning(this, tr("New Source Sheet"), text(result.error()));
        return;
    }
    const auto path = sheetPath(updated.sheets.back());
    const QFileInfo file(path);
    if (file.exists() || file.isSymLink()) {
        QMessageBox::warning(this, tr("New Source Sheet"), tr("A file already exists at that location."));
        return;
    }
    if (const auto result = storage::write(path, Document{storage::newId(), {}, kind}); !result) {
        QMessageBox::warning(this, tr("New Source Sheet"), result.error());
        return;
    }
    if (const auto result = storage::write(projectPath_, updated); !result) {
        const QString detail = QFile::remove(path) ? QString{} : tr("\nThe unregistered sheet remains at %1.").arg(path);
        QMessageBox::warning(this, tr("Save Project"), result.error() + detail);
        return;
    }
    project_ = std::move(updated);
    updateExplorer();
    openSheet(path);
}

bool Window::addProjectImport(const QString& path)
{
    auto updated = project_;
    const auto relative = QFileInfo(projectPath_).absoluteDir().relativeFilePath(path).toStdString();
    if (std::ranges::find(updated.imports, relative) == updated.imports.end()) {
        updated.imports.push_back(relative);
        if (const auto sources = projectSources(&updated); !sources) {
            diagnosticFor("FL106", sources.error());
            return false;
        }
        if (const auto result = storage::write(projectPath_, updated); !result) {
            diagnosticFor("FL106", result.error());
            return false;
        }
        project_ = std::move(updated);
    }
    updateExplorer();
    openSheet(path);
    updateProperties();
    return true;
}

void Window::registerAsset()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    const auto folder = QFileInfo(projectPath_).absoluteDir();
    const auto path = QFileDialog::getOpenFileName(this, tr("Register Project Asset"), folder.absolutePath());
    if (path.isEmpty())
        return;
    auto updated = project_;
    const auto relative = folder.relativeFilePath(QFileInfo(path).canonicalFilePath()).toStdString();
    if (std::ranges::find(updated.assets, relative) != updated.assets.end())
        return;
    updated.assets.push_back(relative);
    if (const auto result = storage::write(projectPath_, updated); !result) {
        diagnosticFor("FL107", result.error());
        return;
    }
    project_ = std::move(updated);
    updateExplorer();
}

void Window::previewAsset(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        showStatus(tr("Could not open %1. %2").arg(QFileInfo(path).fileName(), file.errorString()));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QFileInfo(path).fileName());
    dialog.resize(760, 480);
    auto* layout = new QVBoxLayout(&dialog);
    auto* contents = new QPlainTextEdit(&dialog);
    contents->setReadOnly(true);
    const auto raw = file.read(1024 * 1024);
    QStringDecoder decode(QStringDecoder::Utf8);
    const QString preview = decode(raw);
    contents->setPlainText(decode.hasError() || raw.contains('\0') ?
        tr("Binary file · %1 bytes\n%2").arg(file.size()).arg(path) : preview);
    layout->addWidget(contents);
    if (!file.atEnd())
        layout->addWidget(new QLabel(tr("Preview limited to the first 1 MiB."), &dialog));
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::accept);
    layout->addWidget(close);
    dialog.exec();
}

void Window::importModule(bool dependency)
{
    auto* sheet = currentSheet();
    if (projectPath_.isEmpty() || debugging_ || (dependency && (!sheet || sheet->document().kind != SheetKind::Module)))
        return;
    const auto folder = QFileInfo(dependency ? sheet->path() : projectPath_).absoluteDir();
    const auto path = QFileDialog::getOpenFileName(this, tr("Import Module"), folder.absolutePath(), tr("FlowLang Modules (*.module)"));
    if (path.isEmpty())
        return;
    if (dependency) {
        auto draft = sheet->document();
        const auto relative = folder.relativeFilePath(path).toStdString();
        if (std::ranges::find(draft.imports, relative) != draft.imports.end())
            return;
        draft.imports.push_back(relative);
        if (const auto sources = projectSources(nullptr, sheet->path(), &draft); !sources) {
            diagnosticFor("FL106", sources.error());
            return;
        }
        sheet->addModuleImport(relative);
        updateExplorer();
    } else {
        addProjectImport(QFileInfo(path).canonicalFilePath());
    }
}

void Window::openSheet(const QString& path)
{
    if (auto* sheet = openTab(path)) {
        tabs_->setCurrentWidget(sheet);
        return;
    }
    if (QFileInfo(path).isSymLink()) {
        showStatus(tr("Source sheet links are unsupported."));
        return;
    }
    auto document = storage::readDocument(path);
    if (!document) {
        showStatus(tr("Could not open %1. %2").arg(QFileInfo(path).fileName(), document.error()));
        return;
    }
    auto* sheet = new Sheet(path, std::move(*document), theme_, tabs_);
    const auto documentId = text(sheet->document().id);
    sheet->setEditingLocked(debugging_);
    sheet->setBreakpoints(breakpoints_.value(documentId));
    connect(sheet, &Sheet::breakpointChanged, this, [this, documentId](const QString& block, bool enabled) {
        if (enabled)
            breakpoints_[documentId].insert(block);
        else
            breakpoints_[documentId].remove(block);
        saveDebuggerSettings();
        if (debugging_ && runner_.state() == QProcess::Running)
            runner_.write(QJsonDocument(QJsonObject{{"command", "breakpoints"}, {"points", breakpointPayload()}})
                .toJson(QJsonDocument::Compact) + '\n');
    });
    sheet->setLibraryFactory([this, sheet](QStringView token, std::string_view target, bool configure) {
        return libraryEntry(*sheet, token, target, configure);
    });
    connect(sheet, &Sheet::populateCallActions, this, [this, sheet](QMenu& menu, QMenu& standard) {
        if (!calls_.empty()) {
            auto* calls = menu.addMenu(icon(Icon::File), tr("Project Functions and Methods"));
            for (const auto& call : calls_) {
                const auto name = text(call.target);
                calls->addAction(name, sheet, [sheet, name] { sheet->insertLibrary(QStringLiteral("call:") + name); });
            }
        }
        QHash<QString, QMenu*> categories;
        for (auto* action : standard.actions())
            if (auto* section = action->menu())
                categories.insert(action->text(), section);
        for (const auto& builtin : builtins) {
            const auto category = builtinCategory(builtin.name);
            auto*& group = categories[category];
            if (!group)
                group = standard.addMenu(category);
            const auto name = QString::fromUtf8(builtin.name);
            group->addAction(name, sheet, [sheet, name] { sheet->insertLibrary(QStringLiteral("standard:") + name); });
        }
    });
    connect(sheet, &Sheet::libraryInserted, this, [this, sheet] {
        QTimer::singleShot(0, sheet, [this, sheet] {
            if (currentSheet() == sheet)
                focusInsertedBlock();
        });
    });
    histories_.addStack(&sheet->history());
    connect(sheet, &Sheet::blockSelected, this, &Window::updateProperties);
    connect(sheet, &Sheet::editRequested, this, [this] {
        propertiesDock_->show();
        propertiesDock_->raise();
        if (definition_->isVisible()) {
            editSelectedDefinition();
        } else if (callTarget_->isVisible()) {
            callTarget_->setFocus();
        } else if (value_->isVisible()) {
            value_->setFocus();
            value_->selectAll();
        }
    });
    connect(sheet, &Sheet::message, this, &Window::showStatus);
    connect(&sheet->history(), &QUndoStack::cleanChanged, this, [this, sheet](bool clean) {
        const auto title = QFileInfo(sheet->path()).fileName();
        tabs_->setTabText(tabs_->indexOf(sheet), clean ? title : title + '*');
    });
    const auto index = tabs_->addTab(sheet, icon(Icon::File), QFileInfo(path).fileName());
    auto* closeSlot = new QWidget(tabs_->tabBar());
    closeSlot->setFixedSize(32, 24);
    auto* closeLayout = new QHBoxLayout(closeSlot);
    closeLayout->setContentsMargins(1, 1, 9, 1);
    auto* closeTab = new QToolButton(closeSlot);
    closeTab->setObjectName("sourceTabClose");
    closeTab->setIcon(icon(Icon::Close));
    closeTab->setIconSize(QSize(17, 17));
    closeTab->setFixedSize(22, 22);
    closeTab->setFocusPolicy(Qt::NoFocus);
    closeTab->setToolTip(tr("Close %1").arg(QFileInfo(path).fileName()));
    closeTab->setAccessibleName(closeTab->toolTip());
    closeLayout->addWidget(closeTab);
    connect(closeTab, &QToolButton::clicked, this, [this, sheet] { closeSheet(tabs_->indexOf(sheet)); });
    tabs_->tabBar()->setTabButton(index, QTabBar::RightSide, closeSlot);
    tabs_->setCurrentIndex(index);
}

void Window::closeSheet(int index)
{
    if (debugging_) {
        showStatus(tr("Stop debugging before closing a source sheet."));
        return;
    }
    if (auto* sheet = sheetAt(index); sheet && confirmSave(sheet)) {
        histories_.removeStack(&sheet->history());
        tabs_->removeTab(index);
        sheet->deleteLater();
    }
}

bool Window::confirmSave(Sheet* only)
{
    commitProperties();
    bool unsaved = false;
    for (int index = 0; index < tabs_->count(); ++index) {
        auto* sheet = sheetAt(index);
        if ((!only || sheet == only) && !sheet->history().isClean()) {
            unsaved = true;
            break;
        }
    }
    if (!unsaved)
        return true;
    const auto choice = QMessageBox::question(this, tr("Unsaved Changes"), tr("Save the changes to your source sheets?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (choice == QMessageBox::Save)
        return only ? only->save() : saveAll();
    return choice == QMessageBox::Discard;
}

bool Window::saveAll()
{
    commitProperties();
    for (int index = 0; index < tabs_->count(); ++index) {
        auto* sheet = sheetAt(index);
        if (!sheet->history().isClean() && !sheet->save())
            return false;
    }
    showStatus(tr("Source sheets saved."));
    return true;
}

void Window::updateExplorer()
{
    explorer_->clear();
    if (projectPath_.isEmpty())
        return;
    auto* root = new QTreeWidgetItem(explorer_, {text(project_.name)});
    root->setIcon(0, icon(Icon::Brand));
    auto* sheets = new QTreeWidgetItem(root, {tr("Event Sheets")});
    sheets->setIcon(0, icon(Icon::Folder));
    QTreeWidgetItem* types = nullptr;
    QTreeWidgetItem* functions = nullptr;
    for (const auto& file : project_.sheets) {
        const bool isTypes = sheetKind(file) == SheetKind::Types;
        if (isTypes && !types) {
            types = new QTreeWidgetItem(root, {tr("Types")});
            types->setIcon(0, icon(Icon::Folder));
            types->setExpanded(true);
        }
        const auto path = sheetPath(file);
        auto* category = isTypes ? types : sheets;
        if (!isTypes) {
            const auto loaded = storage::readDocument(path);
            if (loaded && std::ranges::any_of(loaded->blocks, [](const Block& block) {
                    return std::holds_alternative<Routine>(block.content);
                }) && std::ranges::none_of(loaded->blocks, [](const Block& block) {
                    return std::holds_alternative<ApplicationStart>(block.content);
                })) {
                if (!functions) {
                    functions = new QTreeWidgetItem(root, {tr("Functions")});
                    functions->setIcon(0, icon(Icon::File));
                    functions->setExpanded(true);
                }
                category = functions;
            }
        }
        auto* item = new QTreeWidgetItem(category, {text(file)});
        item->setData(0, Qt::UserRole, path);
        item->setIcon(0, icon(Icon::File));
    }
    if (!project_.imports.empty()) {
        auto* modules = new QTreeWidgetItem(root, {tr("Modules")});
        modules->setIcon(0, icon(Icon::Folder));
        const auto addModule = [&](const QString& path, const QString& title) {
            auto* item = new QTreeWidgetItem(modules, {title});
            item->setIcon(0, icon(Icon::Panels));
            item->setToolTip(0, path);
            item->setData(0, Qt::UserRole, path);
            for (const auto& name : project_.imports)
                if (path == sheetPath(name) || path == QFileInfo(sheetPath(name)).canonicalFilePath()) {
                    item->setData(0, Qt::UserRole + 2, text(name));
                    break;
                }
        };
        if (const auto sources = projectSources()) {
            for (std::size_t i = 0; i < sources->documents.size(); ++i) {
                const auto& module = sources->documents[i];
                if (module.kind == SheetKind::Module)
                    addModule(sources->paths.at(qsizetype(i)), text(module.module));
            }
        } else {
            for (const auto& name : project_.imports) {
                const auto path = sheetPath(name);
                addModule(path, QFileInfo(path).fileName());
            }
        }
        modules->setExpanded(true);
    }
    if (!project_.assets.empty()) {
        auto* assets = new QTreeWidgetItem(root, {tr("Assets")});
        assets->setIcon(0, icon(Icon::Folder));
        for (const auto& name : project_.assets) {
            const auto path = sheetPath(name);
            auto* item = new QTreeWidgetItem(assets, {text(name)});
            item->setIcon(0, icon(Icon::File));
            item->setToolTip(0, path);
            item->setData(0, Qt::UserRole, path);
            item->setData(0, Qt::UserRole + 1, true);
            item->setData(0, Qt::UserRole + 2, text(name));
        }
        assets->setExpanded(true);
    }
    root->setExpanded(true);
    sheets->setExpanded(true);
}

Sheet* Window::currentSheet() const
{
    return sheetAt(tabs_->currentIndex());
}

Sheet* Window::sheetAt(int index) const
{
    return qobject_cast<Sheet*>(tabs_->widget(index));
}

Sheet* Window::openTab(const QString& path) const
{
    for (int index = 0; index < tabs_->count(); ++index) {
        auto* sheet = sheetAt(index);
        if (sheet->path() == path)
            return sheet;
    }
    return nullptr;
}

void Window::updateActions()
{
    const auto* sheet = currentSheet();
    const bool canEdit = !debugging_ && sheet && sheet->selectedBlock();
    const bool projectOpen = !projectPath_.isEmpty();
    const bool running = runner_.state() != QProcess::NotRunning;
    const bool publishing = linker_.state() != QProcess::NotRunning;
    newSheetAction_->setEnabled(projectOpen && !debugging_);
    newTypesAction_->setEnabled(projectOpen && !debugging_);
    newModuleAction_->setEnabled(projectOpen && !debugging_);
    importModuleAction_->setEnabled(projectOpen && !debugging_);
    dependencyAction_->setEnabled(projectOpen && !debugging_ && sheet && sheet->document().kind == SheetKind::Module);
    saveAction_->setEnabled(sheet);
    saveAllAction_->setEnabled(tabs_->count() > 0);
    deleteAction_->setEnabled(canEdit);
    moveUpAction_->setEnabled(canEdit);
    moveDownAction_->setEnabled(canEdit);
    runAction_->setEnabled(projectOpen && (!running || debugPaused_));
    runAction_->setText(debugPaused_ ? tr("Continue") : tr("Run"));
    debugAction_->setEnabled(projectOpen && !running && !publishing);
    profileAction_->setEnabled(projectOpen && !running && !publishing);
    breakpointAction_->setEnabled(sheet && sheet->canBreakAt(sheet->selectedId()));
    pauseAction_->setEnabled(debugging_ && running && !debugPaused_ && !pauseRequested_);
    for (auto* action : {continueAction_, stepIntoAction_, stepOverAction_})
        action->setEnabled(debugPaused_);
    stepOutAction_->setEnabled(debugPaused_ && debugDepth_ > 1);
    stopAction_->setEnabled(running);
    stopAction_->setVisible(running);
    buildAction_->setEnabled(projectOpen && !debugging_);
    publishAction_->setEnabled(projectOpen && !publishing && !debugging_);
    publishTarget_->setEnabled(!publishing && !debugging_);
}

std::expected<std::vector<Document>, QString> Window::sourceDocuments() const
{
    return projectSources().transform([](storage::Sources&& sources) { return std::move(sources.documents); });
}

std::expected<storage::Sources, QString> Window::projectSources(const Project* project,
    const QString& draftPath, const Document* draft) const
{
    return storage::loadSources(projectPath_, project ? *project : project_,
        [this, &draftPath, draft](const QString& path) -> std::expected<Document, QString> {
        if (draft && path == draftPath)
            return *draft;
        if (const auto* sheet = openTab(path))
            return sheet->document();
        return storage::readDocument(path);
    });
}

std::optional<Program> Window::compile()
{
    commitProperties();
    problems_->clear();
    const auto documents = sourceDocuments();
    if (!documents) {
        diagnosticFor("FL201", documents.error());
        return std::nullopt;
    }
    auto program = analyze(*documents);
    if (!program) {
        showDiagnostic(program.error());
        return std::nullopt;
    }
    return std::move(*program);
}

void Window::build()
{
    const auto program = compile();
    if (!program)
        return;
    const auto object = emitNativeObject(*program);
    if (!object) {
        diagnosticFor("FL202", text(object.error()));
        return;
    }
    outputDock_->show();
    outputDock_->raise();
    writeOutput(tr("Built native object (%1 bytes).\n").arg(object->size()));
    showStatus(tr("Build succeeded."));
}

void Window::run()
{
    if (debugPaused_)
        debuggerCommand(QStringLiteral("continue"));
    else
        startRun(false);
}

void Window::startRun(bool debugging, bool profiling)
{
    if (runner_.state() != QProcess::NotRunning)
        return;
    commitProperties();
    problems_->clear();
    const auto project = projectSources();
    if (!project) {
        diagnosticFor("FL105", project.error());
        return;
    }
    if (projectPath_.isEmpty())
        return;

    QJsonArray sources;
    debugFiles_.clear();
    debugPaths_.clear();
    for (std::size_t i = 0; i < project->documents.size(); ++i) {
        const auto& document = project->documents[i];
        const auto path = project->paths.at(qsizetype(i));
        sources.append(storage::encode(document));
        debugFiles_.insert(text(document.id), QFileInfo(path).fileName());
        debugPaths_.insert(text(document.id), path);
    }
    debugging_ = debugging;
    debugPaused_ = false;
    pauseRequested_ = false;
    debugDepth_ = 0;
    runnerMessages_.clear();
    outputDecoder_.resetState();
    output_->clear();
    runPayload_ = QJsonDocument(QJsonObject{{"sources", sources}, {"profile", profiling},
        {"breakpoints", debugging ? breakpointPayload() : QJsonArray{}}})
        .toJson(QJsonDocument::Compact) + '\n';
    consoleInputRow_->hide();
    if (debugging_) {
        setDebugEditingLock(true);
        debugger_->clearFrames(tr("Debugger starting…"));
        debuggerDock_->show();
        debuggerDock_->raise();
    } else if (profiling) {
        profileResults_->clear();
        profilerDock_->show();
        profilerDock_->raise();
    } else {
        outputDock_->show();
        outputDock_->raise();
    }
    runner_.setWorkingDirectory(QFileInfo(projectPath_).absolutePath());
    const auto installedRunner = publishing::runnerPath();
    runner_.start(installedRunner.isEmpty() ? QString::fromUtf8(FLOWLANG_RUNNER_PATH) : installedRunner, debugging ? QStringList{"--debug"} : QStringList{"--interactive"});
    showStatus((debugging ? tr("Debugging %1…") : profiling ? tr("Profiling %1…") : tr("Running %1…")).arg(text(project_.name)));
    updateActions();
}

void Window::debuggerCommand(const QString& command)
{
    if (!debugging_ || runner_.state() != QProcess::Running)
        return;
    if (command == "pause") {
        if (debugPaused_ || pauseRequested_)
            return;
        pauseRequested_ = true;
        showStatus(tr("Waiting for the next executable block…"));
    } else {
        if (!debugPaused_)
            return;
        debugPaused_ = false;
        debugger_->clearFrames(tr("Running…"));
        for (int i = 0; i < tabs_->count(); ++i)
            sheetAt(i)->setExecutionBlock({});
        showStatus(tr("Debugging %1…").arg(text(project_.name)));
    }
    runner_.write(QJsonDocument(QJsonObject{{"command", command}}).toJson(QJsonDocument::Compact) + '\n');
    updateActions();
}

void Window::readRunnerMessages(bool final)
{
    runnerMessages_.append(runner_.readAllStandardError());
    if (final && !runnerMessages_.endsWith('\n'))
        runnerMessages_.append('\n');
    qsizetype offset = 0;
    for (auto end = runnerMessages_.indexOf('\n', offset); end >= 0;
         end = runnerMessages_.indexOf('\n', offset)) {
        const auto line = runnerMessages_.sliced(offset, end - offset).trimmed();
        offset = end + 1;
        if (line.isEmpty())
            continue;
        if (line.startsWith("@flowdebug ")) {
            const auto event = QJsonDocument::fromJson(line.sliced(11)).object();
            if (event["event"] == "finished") {
                runner_.closeWriteChannel();
            } else if (event["event"] == "profile") {
                auto rows = event["rows"].toArray();
                std::vector<QJsonObject> timings;
                for (const auto& row : rows)
                    timings.push_back(row.toObject());
                std::ranges::sort(timings, std::greater{}, [](const QJsonObject& row) { return row["self"].toInteger(); });
                for (const auto& timing : timings) {
                    const auto elapsed = [&](const char* field) {
                        return QString::number(timing[field].toInteger() / 1000000.0, 'f', 3);
                    };
                    new QTreeWidgetItem(profileResults_, {timing["name"].toString(),
                        QString::number(timing["calls"].toInteger()), elapsed("total"), elapsed("self")});
                }
            } else if (event["event"] == "input") {
                consoleInput_->clear();
                consoleInputRow_->show();
                outputDock_->show();
                outputDock_->raise();
                consoleInput_->setFocus();
                showStatus(tr("Waiting for console input."));
            } else if (debugging_ && event["event"] == "paused") {
                debugPaused_ = true;
                pauseRequested_ = false;
                const auto frames = event["frames"].toArray();
                if (frames.isEmpty()) {
                    debugPaused_ = false;
                    continue;
                }
                debugDepth_ = static_cast<int>(frames.size());
                const auto current = frames.first().toObject();
                debugger_->setFrames(frames, debugFiles_);
                const auto document = current["document"].toString();
                const auto block = current["block"].toString();
                for (int i = 0; i < tabs_->count(); ++i) {
                    auto* sheet = sheetAt(i);
                    sheet->setExecutionBlock(text(sheet->document().id) == document ? block : QString{});
                }
                debuggerDock_->show();
                debuggerDock_->raise();
                showStatus(event["reason"] == "breakpoint" ? tr("Paused at breakpoint.") : tr("Debugger paused."));
                updateActions();
            }
            continue;
        }
        const auto error = QJsonDocument::fromJson(line).object();
        if (error.contains("code") && error.contains("message")) {
            showDiagnostic({error["code"].toString().toStdString(), error["message"].toString().toStdString(),
                {error["document"].toString().toStdString(), error["block"].toString().toStdString()}});
        } else {
            writeOutput(QString::fromUtf8(line) + '\n');
        }
    }
    if (offset)
        runnerMessages_.remove(0, offset);
}

void Window::replyConsoleInput(bool eof)
{
    if (consoleInputRow_->isHidden() || runner_.state() != QProcess::Running)
        return;
    runner_.write(QJsonDocument(QJsonObject{{"command", eof ? "inputEof" : "input"}, {"text", consoleInput_->text()}})
        .toJson(QJsonDocument::Compact) + '\n');
    consoleInputRow_->hide();
    showStatus(tr("Running %1…").arg(text(project_.name)));
}

void Window::setDebugEditingLock(bool locked)
{
    for (int i = 0; i < tabs_->count(); ++i)
        sheetAt(i)->setEditingLocked(locked);
    inspectorFields_->setEnabled(!locked);
    blockBehavior_->setEnabled(!locked);
    blockDetails_->setEnabled(!locked);
    library_->setEnabled(!locked);
    insertBlock_->setEnabled(!locked && !entryToken(library_->currentItem()).isEmpty());
    auto* sheet = currentSheet();
    histories_.setActiveStack(sheet && !locked ? &sheet->history() : nullptr);
}

void Window::resetDebugger(const QString& status)
{
    debugging_ = false;
    debugPaused_ = false;
    pauseRequested_ = false;
    debugDepth_ = 0;
    for (int i = 0; i < tabs_->count(); ++i)
        sheetAt(i)->setExecutionBlock({});
    debugger_->clearFrames(status);
    setDebugEditingLock(false);
}

void Window::showSource(const QString& document, const QString& block)
{
    if (document.isEmpty())
        return;
    QString path;
    if (debugging_) {
        path = debugPaths_.value(document);
    } else if (const auto sources = projectSources()) {
        for (std::size_t i = 0; i < sources->documents.size(); ++i)
            if (text(sources->documents[i].id) == document) {
                path = sources->paths.at(qsizetype(i));
                break;
            }
    }
    if (path.isEmpty())
        return;
    openSheet(path);
    if (auto* sheet = currentSheet(); sheet && sheet->path() == path && !block.isEmpty())
        sheet->selectBlock(block.toStdString());
}

QJsonArray Window::breakpointPayload() const
{
    QJsonArray result;
    for (auto it = breakpoints_.cbegin(); it != breakpoints_.cend(); ++it)
        for (const auto& block : it.value())
            result.push_back(QJsonObject{{"document", it.key()}, {"block", block}});
    return result;
}

void Window::loadDebuggerSettings()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("debugger/") + QString::fromLatin1(QByteArray::fromStdString(project_.id).toHex()));
    breakpoints_.clear();
    for (const auto& item : QJsonDocument::fromJson(settings.value("breakpoints").toByteArray()).array()) {
        const auto point = item.toObject();
        breakpoints_[point["document"].toString()].insert(point["block"].toString());
    }
    debugger_->setWatches(settings.value("watches").toStringList());
    debugger_->clearFrames(tr("Start Debug to inspect the program."));
}

void Window::saveDebuggerSettings() const
{
    if (projectPath_.isEmpty())
        return;
    QSettings settings;
    settings.beginGroup(QStringLiteral("debugger/") + QString::fromLatin1(QByteArray::fromStdString(project_.id).toHex()));
    settings.setValue("breakpoints", QJsonDocument(breakpointPayload()).toJson(QJsonDocument::Compact));
    settings.setValue("watches", debugger_->watches());
}

void Window::publish()
{
    const auto program = compile();
    if (!program)
        return;
    const auto* target = findPublishTarget(publishTarget_->currentData().toString().toStdString());
    if (!target)
        return;
    const bool windows = target->platform == Platform::Windows;
    const auto name = text(project_.name) + (windows ? QStringLiteral(".exe") : QString{});
    const auto filter = windows ? tr("Windows Executables (*.exe)") : tr("All Files (*)");
    const auto filename = QFileDialog::getSaveFileName(this, tr("Publish for %1").arg(QString::fromUtf8(target->label)),
        QFileInfo(projectPath_).absoluteDir().filePath(name), filter);
    if (filename.isEmpty())
        return;
    const auto destination = publishing::destinationFor(*target, filename);
    const auto sources = projectSources();
    if (!sources) {
        diagnosticFor("FL201", sources.error());
        return;
    }
    if (!publishing::canPublishTo(destination, projectPath_, sources->paths + sources->assets)) {
        diagnosticFor("FL204", tr("Choose a destination outside the project's source files and assets."));
        return;
    }
    auto staged = publishing::prepare(*program, *target, destination);
    if (!staged) {
        diagnosticFor("FL205", staged.error());
        return;
    }
    stagedPublish_ = std::make_unique<publishing::StagedPublish>(std::move(*staged));
    linker_.start(stagedPublish_->driver, stagedPublish_->arguments);
    showStatus(tr("Linking for %1…").arg(QString::fromUtf8(target->label)));
    updateActions();
}

void Window::finishPublish(int exitCode, QProcess::ExitStatus status)
{
    if (!stagedPublish_)
        return;
    if (exitCode != 0 || status != QProcess::NormalExit) {
        diagnosticFor("FL207", QString::fromUtf8(linker_.readAllStandardError()).trimmed());
    } else if (const auto result = publishing::install(*stagedPublish_); !result) {
        diagnosticFor("FL208", result.error());
    } else {
        outputDock_->show();
        outputDock_->raise();
        writeOutput(tr("Published %1\n").arg(stagedPublish_->destination));
        showStatus(tr("Publish succeeded."));
    }
    stagedPublish_.reset();
    updateActions();
}

void Window::showDiagnostic(const Diagnostic& error)
{
    auto* item = new QListWidgetItem(tr("%1  %2").arg(text(error.code), text(error.message)), problems_);
    item->setData(Qt::UserRole, text(error.location.documentId));
    item->setData(Qt::UserRole + 1, text(error.location.blockId));
    problemsDock_->show();
    problemsDock_->raise();
    showStatus(text(error.message));
}

void Window::diagnosticFor(const QString& code, const QString& message)
{
    showDiagnostic({code.toStdString(), message.toStdString(), {}});
}

void Window::writeOutput(const QString& text)
{
    if (!text.isEmpty()) {
        output_->moveCursor(QTextCursor::End);
        output_->insertPlainText(text);
    }
}

void Window::showStatus(const QString& text)
{
    statusText_->setText(text);
}

void Window::closeEvent(QCloseEvent* event)
{
    if (linker_.state() != QProcess::NotRunning) {
        showStatus(tr("Publishing is in progress."));
        event->ignore();
        return;
    }
    if (!confirmSave()) {
        event->ignore();
        return;
    }
    if (runner_.state() != QProcess::NotRunning) {
        runner_.kill();
        runner_.waitForFinished(1000);
    }
    QSettings preferences;
    preferences.setValue("window/layout", saveState());
    preferences.setValue("window/layoutVersion", 3);
    preferences.setValue("window/geometry", saveGeometry());
    event->accept();
}

} // namespace flow::studio
