#include "studio/window.h"
#include "studio/localization.h"
#include "studio/dialog.h"

#include "compiler/native.h"
#include "compiler/refactor.h"
#include "compiler/expression.h"
#include "execution/publish.h"
#include "execution/bindings.h"
#include "document/storage.h"
#include "studio/sheet.h"
#include "studio/debugger.h"
#include "studio/profiler.h"
#include "studio/icons.h"
#include "studio/expressionedit.h"
#include "studio/inlineexpression.h"
#include "studio/dataeditor.h"
#include "studio/uidesigner.h"
#include "studio/visualdata.h"
#include "studio/pixelart.h"

#include <QAction>
#include <QCloseEvent>
#include <QClipboard>
#include <QCheckBox>
#include <QComboBox>
#include <QColorDialog>
#include <QCompleter>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QDockWidget>
#include <QDrag>
#include <QDropEvent>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QPointer>
#include <QProcess>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStringListModel>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <utility>
#include <chrono>
#include <map>
#include <set>
#include <tuple>

namespace flow::studio {
namespace {

QString text(std::string_view value)
{
    return QString::fromUtf8(value);
}

QString withExtension(QString path, const QString& suffix)
{
    if (!path.endsWith(suffix, Qt::CaseInsensitive))
        path += suffix;
    return path;
}

QString promptFileName(QWidget* parent, const QString& title, const QString& initial, const QString& label = {})
{
    QInputDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setLabelText(label.isEmpty() ? QObject::tr("File name") : label);
    dialog.setTextValue(initial);
    dialog.resize(qMin(420, dialog.screen()->availableGeometry().width()), dialog.sizeHint().height());
    return dialog.exec() == QDialog::Accepted ? dialog.textValue().trimmed() : QString{};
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
    for (const auto& [routine, document, block, library] : symbols.routines)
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
    if (name.starts_with("Convert.")) return QObject::tr("Conversion");
    if (name.starts_with("Save.")) return QObject::tr("Saves");
    return QCoreApplication::translate("StandardLibrary", std::string(name.substr(0, name.find('.'))).c_str());
}

std::vector<std::pair<std::string, std::string>> sceneOutline(const Document& document)
{
    std::vector<std::pair<std::string, std::string>> scenes;
    for (const auto& block : document.blocks)
        if (const auto* scene = std::get_if<Scene>(&block.content))
            scenes.emplace_back(block.id, scene->name);
    return scenes;
}

const Builtin* findBuiltin(std::string_view target)
{
    const auto found = std::ranges::find(builtins, target, &Builtin::name);
    return found == std::end(builtins) ? nullptr : found;
}

QString callToken(const Callable& call)
{
    const QJsonArray identity{text(call.target), text(call.documentId), text(call.blockId)};
    return QStringLiteral("call:") + QString::fromUtf8(QJsonDocument(identity).toJson(QJsonDocument::Compact));
}

QString entryToken(const QTreeWidgetItem* item)
{
    if (!item || item->isDisabled() || item->isHidden())
        return {};
    if (const auto kind = item->data(0, Qt::UserRole); kind.isValid())
        return libraryToken(static_cast<BlockKind>(kind.toInt()));
    if (const auto builtin = item->data(0, Qt::UserRole + 2); builtin.isValid())
        return QStringLiteral("standard:") + builtin.toString();
    if (const auto op = item->data(0, Qt::UserRole + 3); op.isValid())
        return QStringLiteral("operator:") + op.toString();
    if (const auto call = item->data(0, Qt::UserRole + 4); call.isValid())
        return call.toString();
    return {};
}

constexpr int libraryDividerRole = Qt::UserRole + 10;

class LibraryTree final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

protected:
    void drawRow(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (index.data(libraryDividerRole).toBool()) {
            painter->save();
            painter->setPen(palette().color(QPalette::Mid));
            const auto y = option.rect.center().y();
            painter->drawLine(6, y, viewport()->width() - 7, y);
            painter->restore();
            return;
        }
        QTreeWidget::drawRow(painter, option, index);
    }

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

} // namespace

Window::Window(QWidget* parent) : QMainWindow(parent)
{
    connect(&workspaceTimer_, &QTimer::timeout, this, &Window::checkWorkspace);
    setObjectName("studioWindow");
    setWindowTitle(tr("FlowLang Studio"));
    resize(1540, 875);
    setWindowIcon(icon(Icon::Brand));
    setDockNestingEnabled(true);
    setDockOptions(dockOptions() | QMainWindow::AllowNestedDocks);
    setTabPosition(Qt::RightDockWidgetArea, QTabWidget::North);
    setTabPosition(Qt::BottomDockWidgetArea, QTabWidget::North);

    const QSettings preferences;
    editorPreferences_.expressionDisplay = preferences.value("editor/expressionDisplay") == "compact" ?
        ExpressionDisplay::Compact : ExpressionDisplay::Full;
    editorPreferences_.textSize = qBound(10, preferences.value("editor/textSize", 13).toInt(), 24);
    editorPreferences_.signatureHints = preferences.value("editor/signatureHints", true).toBool();
    const int savedHints = preferences.value("editor/argumentHints", int(ArgumentHints::Multiple)).toInt();
    if (savedHints >= int(ArgumentHints::Multiple) && savedHints <= int(ArgumentHints::Off))
        argumentHints_ = static_cast<ArgumentHints>(savedHints);
    rememberLayout_ = preferences.value("workspace/rememberLayout", true).toBool();
    followDebugger_ = preferences.value("debugger/followPausedBlock", true).toBool();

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

    originalLayout_ = saveState();
    restoreGeometry(preferences.value("window/geometry").toByteArray());
    const bool restored = rememberLayout_ && restoreState(preferences.value("window/layout").toByteArray());
    if (pinWatchAction_->isChecked()) {
        watchesDock_->setFloating(false);
        watchesDock_->show();
    }
    updateDockHeaders();
    changeTheme(preferences.value("appearance/theme").toString() == "light" ? Theme::Light : Theme::Dark);

    diagnosticTimer_.setSingleShot(true);
    diagnosticTimer_.setInterval(220);
    diagnosticPoll_.setInterval(35);
    connect(&diagnosticTimer_, &QTimer::timeout, this, &Window::startDiagnostics);
    connect(&diagnosticPoll_, &QTimer::timeout, this, [this] {
        if (diagnosticWork_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        auto result = diagnosticWork_.get();
        diagnosticPoll_.stop();
        if (runningDiagnosticGeneration_ == diagnosticGeneration_) {
            liveDiagnostic_ = std::move(result.error);
            resolvedCalls_ = std::move(result.calls);
            const auto hints = std::make_shared<const ExpressionArgumentHints>(std::move(result.expressionHints));
            for (int i = 0; i < tabs_->count(); ++i)
                sheetAt(i)->setCallSignatures(resolvedCalls_, hints);
            updateDiagnosticDisplay();
            if (!resolvedCalls_.empty() && !qobject_cast<QLineEdit*>(QApplication::focusWidget()))
                updateProperties();
        } else if (!diagnosticTimer_.isActive()) {
            diagnosticTimer_.start(0);
        }
    });

    connect(&runner_, &QProcess::started, this, [this] {
        runner_.write(runPayload_);
        sendSceneOverlays();
        runPayload_.clear();
        if (activeTest_ && !debugging_)
            runner_.closeWriteChannel();
    });
    connect(&runner_, &QProcess::readyReadStandardOutput, this, [this] {
        writeOutput(outputDecoder_(runner_.readAllStandardOutput()));
    });
    connect(&runner_, &QProcess::readyReadStandardError, this, [this] { readRunnerMessages(); });
    connect(&runner_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        writeOutput(outputDecoder_(runner_.readAllStandardOutput()));
        readRunnerMessages(true);
        showSceneInspection({});
        previewScratch_.reset();
        consoleInputRow_->hide();
        const auto message = status == QProcess::NormalExit ? tr("Application exited with code %1.").arg(code)
                                                            : tr("Application terminated.");
        if (debugging_)
            resetDebugger(message);
        if (activeTest_)
            finishTest(status == QProcess::NormalExit && code == 0, testStopReason_.isEmpty() ? message : testStopReason_);
        else
            showStatus(message);
        updateActions();
    });
    connect(&runner_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            previewScratch_.reset();
            diagnosticFor("FL104", runner_.errorString());
            runPayload_.clear();
            if (debugging_)
                resetDebugger(tr("Debugger could not start."));
            if (activeTest_)
                finishTest(false, runner_.errorString());
        }
        updateActions();
    });
    connect(&linker_, &QProcess::finished, this, &Window::finishPublish);
    publishedRunner_.setProcessChannelMode(QProcess::MergedChannels);
    connect(&publishedRunner_, &QProcess::stateChanged, this, &Window::updateActions);
    connect(&publishedRunner_, &QProcess::readyReadStandardOutput, this, [this] {
        writeOutput(publishedOutputDecoder_(publishedRunner_.readAllStandardOutput()));
    });
    connect(&publishedRunner_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (const QString text = publishedOutputDecoder_(publishedRunner_.readAllStandardOutput()); !text.isEmpty())
            writeOutput(text);
        showStatus(status == QProcess::NormalExit ? tr("Published build exited with code %1.").arg(code) :
            tr("Published build stopped."));
    });
    connect(&publishedRunner_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            diagnosticFor("FL209", tr("Could not start the published build. %1").arg(publishedRunner_.errorString()));
    });
    connect(&linker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            if (!stagedPublish_)
                return;
            diagnosticFor("FL203", tr("%1 · %2").arg(stagedPublish_->destination, linker_.errorString()));
            stagedPublish_.reset();
            if (pendingPublications_.empty())
                advancePublish();
            else
                QTimer::singleShot(0, this, &Window::advancePublish);
        }
    });
    updateActions();
    buildWelcome();
    showWelcome();
    if (!restored || preferences.value("window/layoutVersion").toInt() < 3)
        connect(workspace_, &QStackedWidget::currentChanged, this, [this] {
            QTimer::singleShot(0, this, &Window::sizeDefaultDocks);
        }, Qt::SingleShotConnection);
}

Window::~Window()
{
    for (int i = 0; i < tabs_->count(); ++i)
        disconnect(&sheetAt(i)->history(), nullptr, this, nullptr);
    disconnect(&runner_, nullptr, this, nullptr);
    disconnect(&publishedRunner_, nullptr, this, nullptr);
}

void Window::buildDocks()
{
    workspace_ = new QStackedWidget(this);
    tabs_ = new QTabWidget(workspace_);
    tabs_->setObjectName("sourceTabs");
    tabs_->setMovable(true);
    tabs_->setDocumentMode(false);
    workspace_->addWidget(tabs_);
    setCentralWidget(workspace_);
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
        connect(toggleFloat, &QToolButton::clicked, panel, [panel] {
            if (!panel->property("pinned").toBool())
                panel->setFloating(!panel->isFloating());
        });
        auto* closePanel = addButton(Icon::Close, tr("Hide panel"));
        connect(closePanel, &QToolButton::clicked, panel, [panel] {
            if (!panel->property("pinned").toBool())
                panel->hide();
        });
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

    class ExplorerTree final : public QTreeWidget {
    public:
        using QTreeWidget::QTreeWidget;
        std::function<void(const QString&, const QString&, const QString&)> moveEntry;

    protected:
        void startDrag(Qt::DropActions actions) override
        {
            auto* item = currentItem();
            if (!item || !(item->flags() & Qt::ItemIsDragEnabled))
                return;
            QDrag drag(this);
            drag.setMimeData(mimeData({item}));
            drag.exec(actions, Qt::MoveAction);
        }

        void dropEvent(QDropEvent* event) override
        {
            if (event->source() != this || !currentItem())
                return;
            auto* destination = itemAt(event->position().toPoint());
            if (!destination || !destination->data(0, Qt::UserRole).toString().isEmpty())
                return;
            const auto entry = currentItem()->data(0, Qt::UserRole + 2).toString();
            const auto category = currentItem()->data(0, Qt::UserRole + 6).toString();
            if (entry.isEmpty() || category.isEmpty() ||
                destination->data(0, Qt::UserRole + 6).toString() != category)
                return;
            event->setDropAction(Qt::MoveAction);
            event->accept();
            moveEntry(entry, category, destination->data(0, Qt::UserRole + 7).toString());
        }
    };
    auto* projectTree = new ExplorerTree(this);
    projectTree->setDragDropMode(QAbstractItemView::InternalMove);
    projectTree->moveEntry = [this](const QString& entry, const QString& category, const QString& folder) {
        organizeExplorerFile(entry, category, folder);
    };
    explorer_ = projectTree;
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
        else {
            openSheet(path);
            const auto scene = item->data(0, Qt::UserRole + 4).toString();
            if (!scene.isEmpty())
                if (auto* sheet = currentSheet(); sheet && sheet->path() == path)
                    sheet->selectBlock(scene.toStdString());
        }
    });
    explorer_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(explorer_, &QWidget::customContextMenuRequested, this, &Window::showExplorerMenu);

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
    auto* standardRoot = addBranch(tr("Standard Library"), nullptr);
    standardRoot->setIcon(0, icon(Icon::Panels));
    libraryDivider_ = new QTreeWidgetItem(library_);
    libraryDivider_->setFlags(Qt::NoItemFlags);
    libraryDivider_->setData(0, libraryDividerRole, true);
    libraryDivider_->setSizeHint(0, QSize(1, 12));
    const auto categoryFor = [&](const QString& title, bool standard) {
        auto& branches = standard ? standardSections : categories;
        auto*& branch = branches[title];
        if (!branch) {
            branch = addBranch(title, standard ? standardRoot : nullptr);
            branch->setExpanded(title == tr("Variables") || title == tr("Events") || title == tr("Conditions"));
        }
        return branch;
    };
    for (const auto& entry : libraryBlocks()) {
        auto* leaf = new QTreeWidgetItem(categoryFor(tr(entry.category), entry.standard), {tr(entry.title)});
        leaf->setIcon(0, icon(entry.glyph));
        leaf->setData(0, Qt::UserRole, static_cast<int>(entry.kind));
    }
    auto* operators = categoryFor(tr("Operators"), false);
    for (const auto& op : expressionOperators()) {
        const auto token = QString::fromLatin1(op.token);
        auto* leaf = new QTreeWidgetItem(operators, {QStringLiteral("%1  %2").arg(tr(op.label), token)});
        leaf->setIcon(0, icon(token == "&&" || token == "||" || token == "!" ? Icon::Boolean :
            token.contains('=') || token == "<" || token == ">" ? Icon::Compare : Icon::Number));
        leaf->setData(0, Qt::UserRole + 3, token);
        leaf->setToolTip(0, tr("Drop onto a block's expression, or insert into the selected block."));
    }
    auto* interpolate = new QTreeWidgetItem(operators, {tr("Interpolate Text")});
    interpolate->setIcon(0, icon(Icon::Text));
    interpolate->setData(0, Qt::UserRole + 3, QStringLiteral("interpolation"));
    interpolate->setToolTip(0, tr("Drop onto an expression to insert an interpolated string."));
    auto* conversion = categoryFor(tr("Conversion"), true);
    for (const auto target : numericTypes) {
        const auto type = QString::fromUtf8(typeName(target));
        auto* leaf = new QTreeWidgetItem(conversion, {tr("Try Convert to %1").arg(type)});
        leaf->setIcon(0, icon(Icon::Convert));
        leaf->setData(0, Qt::UserRole + 3, QStringLiteral("TryConvert.%1").arg(type));
        leaf->setToolTip(0, tr("Drop onto an expression. Returns Optional<%1>.").arg(type));
    }
    for (const auto& builtin : builtins) {
        const auto name = QString::fromUtf8(builtin.name);
        auto* leaf = new QTreeWidgetItem(categoryFor(builtinCategory(builtin.name), true), {name});
        leaf->setIcon(0, icon(callableIcon(builtin.name)));
        leaf->setData(0, Qt::UserRole + 2, name);
    }
    libraryLayout->addWidget(library_);
    insertBlock_ = new QPushButton(tr("Insert Block"), libraryPanel);
    insertBlock_->setObjectName("insertBlock");
    insertBlock_->setEnabled(false);
    libraryLayout->addWidget(insertBlock_);
    libraryDock_ = dock(tr("Block Library"), "libraryDock", Icon::Panels, libraryPanel, Qt::RightDockWidgetArea);
    tabifyDockWidget(propertiesDock_, libraryDock_);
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
    output_->setMaximumBlockCount(QSettings().value("output/maxLines", 20000).toInt());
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
    sceneInspectorDock_ = dock(tr("Scene Inspector"), "sceneInspectorDock", Icon::Inspect,
        buildSceneInspector(), Qt::BottomDockWidgetArea);
    tabifyDockWidget(outputDock_, sceneInspectorDock_);
    breakpointsDock_ = dock(tr("Breakpoints"), "breakpointsDock", Icon::Inspect, buildBreakpointsPanel(), Qt::BottomDockWidgetArea);
    tabifyDockWidget(outputDock_, breakpointsDock_);
    profiler_ = new ProfilerPanel([this](const QString& document, const QString& block) { showSource(document, block); }, this);
    profilerDock_ = dock(tr("Profiler"), "profilerDock", Icon::Inspect, profiler_, Qt::BottomDockWidgetArea);
    tabifyDockWidget(outputDock_, profilerDock_);
    testDock_ = dock(tr("Test Explorer"), "testExplorerDock", Icon::Compare, buildTestExplorer(), Qt::BottomDockWidgetArea);
    tabifyDockWidget(outputDock_, testDock_);
    outputDock_->raise();
    connect(debugger_, &DebuggerPanel::frameSelected, this, &Window::showSource);
    connect(debugger_, &DebuggerPanel::watchesChanged, this, &Window::saveDebuggerSettings);
    connect(problems_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        const auto path = item->data(Qt::UserRole + 2).toString();
        if (path.endsWith(".ui"))
            openUiLayout(path, item->data(Qt::UserRole + 3).toString());
        else if (!path.isEmpty())
            openData(path, item->data(Qt::UserRole + 3).toString(), item->data(Qt::UserRole + 4).toInt());
        else
            focusDiagnostic(*item);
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
    add(file, tr("New Game Project…"), "newGameProject", {}, &Window::newGameProject, Icon::Add);
    add(file, tr("Open Project"), "openProject", QKeySequence::Open, &Window::openProject, Icon::Folder)->setIconText(tr("Open"));
    const auto projectAction = [this](Icon glyph, const QString& label, auto operation) {
        auto* action = new QAction(icon(glyph), label, this);
        connect(action, &QAction::triggered, this, operation);
        return action;
    };
    newSceneAction_ = projectAction(Icon::Flag, tr("Add Scene…"), [this] { newSheet(SheetKind::Scene); });
    newSheetAction_ = projectAction(Icon::File, tr("New Event Sheet…"), [this] { newSheet(SheetKind::Flow); });
    newFunctionAction_ = projectAction(Icon::Function, tr("New Function Sheet…"), [this] { newSheet(SheetKind::Functions); });
    newFunctionAction_->setObjectName("newFunctionSheet");
    newTestAction_ = projectAction(Icon::Compare, tr("New Test Sheet…"), [this] { newSheet(SheetKind::Tests); });
    newTestAction_->setObjectName("newTestSheet");
    newTypesAction_ = projectAction(Icon::Panels, tr("New Types Sheet…"), [this] { newSheet(SheetKind::Types); });
    newModuleAction_ = projectAction(Icon::Panels, tr("New Module…"), [this] { newSheet(SheetKind::Module); });
    newDataAction_ = projectAction(Icon::Panels, tr("New Data File…"), &Window::newData);
    newDataAction_->setObjectName("newDataFile");
    newUiAction_ = projectAction(Icon::Panels, tr("New UI Layout…"), &Window::newUiLayout);
    newUiAction_->setObjectName("newUiLayout");
    registerUiAction_ = projectAction(Icon::Panels, tr("Register UI Layout…"), &Window::registerUiLayout);
    registerUiAction_->setObjectName("registerUiLayout");
    importModuleAction_ = projectAction(Icon::Folder, tr("Import Module…"), [this] { importModule(); });
    nativeHeaderAction_ = projectAction(Icon::Function, tr("Import C Header…"), &Window::importNativeHeader);
    registerDataAction_ = projectAction(Icon::Panels, tr("Register Data File…"), &Window::registerData);
    registerAssetAction_ = projectAction(Icon::Folder, tr("Register Asset…"), &Window::registerAsset);
    registerAssetAction_->setObjectName("registerProjectAsset");
    browseAssetsAction_ = projectAction(Icon::Folder, tr("Browse Assets…"), &Window::browseAssets);
    browseAssetsAction_->setObjectName("browseProjectAssets");
    newPixelArtAction_ = new QAction(icon(Icon::Pencil), tr("New Pixel Art…"), this);
    newPixelArtAction_->setObjectName("newPixelArt");
    connect(newPixelArtAction_, &QAction::triggered, this, [this] { openPixelArt(); });
    dependencyAction_ = projectAction(Icon::Add, tr("Add Dependency to Module…"), [this] { importModule(true); });
    file->addSeparator();
    newTypesAction_->setObjectName("newTypesSheet");
    newSheetAction_->setObjectName("newSheet");
    auto* newSheetButton = new QToolButton(tabs_);
    newSheetButton->setIcon(icon(Icon::Add));
    newSheetButton->setIconSize(QSize(16, 16));
    newSheetButton->setToolTip(tr("New Source Sheet"));
    newSheetButton->setAccessibleName(newSheetButton->toolTip());
    newSheetButton->setFixedSize(32, 32);
    auto* sheetKinds = new QMenu(newSheetButton);
    populateAddMenu(*sheetKinds);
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
    file->addAction(tr("Review Changes on Disk…"), this, [this] {
        commitProperties();
        if (auto* sheet = currentSheet(); sheet && !debugging_)
            sheet->resolveDiskChange();
    });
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
    edit->addSeparator();
    moveUpAction_ = edit->addAction(tr("Move Block Up"), this, [this] {
        if (auto* sheet = currentSheet())
            sheet->moveBlock(-1);
    });
    moveDownAction_ = edit->addAction(tr("Move Block Down"), this, [this] {
        if (auto* sheet = currentSheet())
            sheet->moveBlock(1);
    });
    toolbar->addSeparator();

    edit->addSeparator();
    edit->addAction(tr("Find in Project…"), QKeySequence("Ctrl+Shift+F"), this, &Window::searchProject)->setObjectName("findInProject");
    edit->addAction(tr("Navigate Back"), QKeySequence("Alt+Left"), this, &Window::navigateBack)->setObjectName("navigateBack");
    edit->addAction(tr("Extract Function…"), this, &Window::extractFunction)->setObjectName("extractFunction");
    projectAddMenu_ = studioMenu->addMenu(tr("&Project"));
    projectAddMenu_->setObjectName("projectAddMenu");
    populateAddMenu(*projectAddMenu_);
    projectAddMenu_->addAction(browseAssetsAction_);
    projectAddMenu_->addSeparator();
    projectFileAction_ = projectAddMenu_->addAction(icon(Icon::File), tr("Project Settings…"), this, &Window::showProjectFile);
    projectFileAction_->setObjectName("viewProjectFile");
    auto* configureProfiles = projectAddMenu_->addAction(icon(Icon::Settings),
        tr("Configure Build Profiles…"), this, &Window::editBuildProfiles);
    projectAddMenu_->addSeparator();
    dependenciesAction_ = projectAddMenu_->addAction(icon(Icon::Settings), tr("Dependencies…"), this, &Window::manageDependencies);
    dependenciesAction_->setObjectName("projectDependencies");

    auto* debug = studioMenu->addMenu(tr("&Debug"));
    runAction_ = add(debug, tr("Run"), "runProject", QKeySequence("F5"), &Window::run, Icon::Run);
    runWithoutDebuggingAction_ = debug->addAction(tr("Run Without Debugging"), QKeySequence("Ctrl+F5"),
        this, [this] { startRun(false); });
    runWithoutDebuggingAction_->setObjectName("runWithoutDebugging");
    profileAction_ = debug->addAction(tr("Profile Run"), this, [this] { startRun(false, true); });
    profileAction_->setObjectName("profileProject");
    stopAction_ = add(debug, tr("Stop"), "stopProject", {}, [this] {
        if (testSources_) {
            pendingTests_.clear();
            testStopReason_ = tr("Stopped.");
        }
        runner_.kill();
    }, Icon::Stop);
    debug->addSeparator();
    buildAction_ = add(debug, tr("Build"), "buildProject", {}, &Window::build, Icon::Build);
    publishAction_ = add(debug, tr("Publish"), "publishProject", {}, &Window::publish, Icon::Publish);
    publishReportAction_ = debug->addAction(tr("Publish Report…"), this, &Window::showPublishReport);
    publishReportAction_->setObjectName("publishReport");
    runPublishedAction_ = debug->addAction(tr("Run Published Build"), this, &Window::runPublishedBuild);
    runPublishedAction_->setObjectName("runPublishedBuild");
    stopPublishedAction_ = debug->addAction(tr("Stop Published Build"), this, [this] { publishedRunner_.terminate(); });
    stopPublishedAction_->setObjectName("stopPublishedBuild");
    debug->addSeparator();
    debugAction_ = add(debug, tr("Debug"), "debugProject", QKeySequence("F6"),
        [this] { startRun(true); }, Icon::Inspect);
    debugFromStartAction_ = debug->addAction(tr("Debug from Start"), this,
        [this] { startRun(true, false, nullptr, false, false, true); });
    debugFromStartAction_->setObjectName("debugFromStart");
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
    debug->addSeparator();
    stepOverAction_ = command(tr("Step Over"), "debugStepOver", "over", QKeySequence("F10"));
    stepIntoAction_ = command(tr("Step Into"), "debugStepInto", "into", QKeySequence("F11"));
    stepOutAction_ = command(tr("Step Out"), "debugStepOut", "out", QKeySequence("Shift+F11"));
    debugger_->setControls({continueAction_, pauseAction_, stepOverAction_, stepIntoAction_, stepOutAction_, stopAction_});
    stopAction_->setShortcut(QKeySequence("Shift+F5"));
    debug->addSeparator();
    breakpointAction_ = debug->addAction(tr("Toggle Breakpoint"), QKeySequence("F9"), this, [this] {
        if (auto* sheet = currentSheet())
            sheet->toggleBreakpoint(text(sheet->selectedId()));
    });
    breakpointAction_->setObjectName("toggleBreakpoint");
    editBreakpointAction_ = debug->addAction(tr("Edit Breakpoint…"), this, [this] {
        if (const auto* sheet = currentSheet())
            editBreakpoint(text(sheet->document().id), text(sheet->selectedId()));
    });
    editBreakpointAction_->setObjectName("editBreakpoint");
    debug->addAction(tr("Show Breakpoints"), this, [this] {
        refreshBreakpointsPanel();
        breakpointsDock_->show();
        breakpointsDock_->raise();
    });

    auto* sceneInspector = debug->addAction(tr("Scene Inspector"), this, [this] {
        sceneInspectorDock_->show();
        sceneInspectorDock_->raise();
    });
    sceneInspector->setObjectName("showSceneInspector");
    setupTestMenu(*studioMenu->addMenu(tr("&Test")));
    auto* view = studioMenu->addMenu(tr("&View"));
    view->addAction(tr("Welcome"), this, &Window::showWelcome)->setObjectName("showWelcome");
    view->addSeparator();
    for (auto* dock : findChildren<QDockWidget*>())
        view->addAction(dock->toggleViewAction());
    view->addSeparator();
    view->addAction(tr("Show Properties and Block Library Side by Side"), this, [this] { setInspectorLayout(true); });
    view->addAction(tr("Tab Properties and Block Library"), this, [this] { setInspectorLayout(false); });
    pinWatchAction_ = view->addAction(tr("Pin Watch Dock"));
    pinWatchAction_->setCheckable(true);
    connect(pinWatchAction_, &QAction::toggled, this, [this](bool pinned) {
        watchesDock_->setProperty("pinned", pinned);
        watchesDock_->setFeatures(pinned ? QDockWidget::NoDockWidgetFeatures :
            QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
        if (pinned) {
            watchesDock_->setFloating(false);
            watchesDock_->show();
        }
        watchesDock_->toggleViewAction()->setEnabled(!pinned);
        QSettings().setValue("appearance/watchPinned", pinned);
    });
    pinWatchAction_->setChecked(QSettings().value("appearance/watchPinned").toBool());
    view->addAction(tr("Reset Workspace Layout"), this, &Window::resetLayout);
    auto* tools = studioMenu->addMenu(tr("&Tools"));
    toolbar->addSeparator();
    auto* spacer = new QWidget(toolbar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolbar->addWidget(spacer);
    auto* targetLabel = new QLabel(tr("Build target"), toolbar);
    targetLabel->setObjectName("targetLabel");
    toolbar->addWidget(targetLabel);
    publishTarget_ = new QComboBox(toolbar);
    publishTarget_->setObjectName("targetValue");
    publishTarget_->setAccessibleName(tr("Build target"));
    publishTarget_->setToolTip(tr("Choose a platform or build profile for Build and Publish."));
    refreshBuildTargets();
    connect(publishTarget_, &QComboBox::currentIndexChanged, this, &Window::refreshBuildTargetSupport);
    connect(publishTarget_, &QComboBox::activated, this, [this] {
        if (publishTarget_->currentData(Qt::UserRole + 1).toBool()) {
            refreshBuildTargets(QSettings().value(buildTargetPreference()).toString());
            editBuildProfiles();
            return;
        }
        if (!projectPath_.isEmpty())
            QSettings().setValue(buildTargetPreference(), publishTarget_->currentData());
        updateActions();
    });
    toolbar->addWidget(publishTarget_);
    buildProfilesButton_ = new QToolButton(toolbar);
    buildProfilesButton_->setObjectName("buildProfiles");
    buildProfilesButton_->setDefaultAction(configureProfiles);
    buildProfilesButton_->setAccessibleName(configureProfiles->text());
    toolbar->addWidget(buildProfilesButton_);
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
    const auto selected = entryToken(library_->currentItem());
    if (projectCalls_) {
        delete projectCalls_;
        projectCalls_ = nullptr;
    }
    QSet<QString> expandedLibraries;
    for (auto it = libraryGroups_.begin(); it != libraryGroups_.end(); ++it) {
        if (it.value()->isExpanded())
            expandedLibraries.insert(it.key());
        delete it.value();
    }
    libraryGroups_.clear();
    QHash<QString, int> targetCounts;
    QHash<QTreeWidgetItem*, QHash<QString, QTreeWidgetItem*>> nativeCategories;
    for (const auto& call : calls_)
        ++targetCounts[text(call.target)];
    for (const auto& call : calls_) {
        QTreeWidgetItem* branch;
        if (call.library.empty()) {
            if (!projectCalls_) {
                projectCalls_ = new QTreeWidgetItem(library_, {tr("Project Functions and Methods")});
                projectCalls_->setFlags(projectCalls_->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));
                projectCalls_->setExpanded(true);
            }
            branch = projectCalls_;
        } else {
            const auto module = text(call.library);
            auto*& group = libraryGroups_[module];
            if (!group) {
                group = new QTreeWidgetItem({module});
                auto font = group->font(0);
                font.setBold(true);
                group->setFont(0, font);
                group->setIcon(0, icon(Icon::Panels));
                group->setFlags(group->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));
                library_->insertTopLevelItem(library_->indexOfTopLevelItem(libraryDivider_), group);
                group->setExpanded(expandedLibraries.contains(module));
            }
            branch = group;
        }
        if (!call.signature.nativeCategory.empty()) {
            const auto title = text(call.signature.nativeCategory);
            auto*& category = nativeCategories[branch][title];
            if (!category) {
                category = new QTreeWidgetItem(branch, {title});
                category->setFlags(category->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));
                category->setExpanded(true);
            }
            branch = category;
        }
        const auto target = text(call.target);
        const auto signature = callableSignature(call);
        const auto label = targetCounts[target] > 1 || !call.signature.typeParameters.empty() ? signature : target;
        auto* leaf = new QTreeWidgetItem(branch, {label});
        leaf->setIcon(0, icon(callableIcon(call.target)));
        leaf->setData(0, Qt::UserRole + 1, target);
        leaf->setData(0, Qt::UserRole + 4, callToken(call));
        leaf->setToolTip(0, signature);
        if (entryToken(leaf) == selected)
            library_->setCurrentItem(leaf);
    }
    const auto filter = librarySearch_->text().trimmed();
    const auto* sheet = currentSheet();
    const bool types = sheet && sheet->document().kind == SheetKind::Types;
    const bool module = sheet && sheet->document().kind == SheetKind::Module;
    const bool sceneSheet = sheet && sheet->document().kind == SheetKind::Scene;
    const bool functionSheet = sheet && sheet->document().kind == SheetKind::Functions;
    const bool testSheet = sheet && sheet->document().kind == SheetKind::Tests;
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
            const bool member = kind == BlockKind::Method || kind == BlockKind::Constructor || kind == BlockKind::Property;
            const bool definition = kind == BlockKind::Struct || kind == BlockKind::ValueStruct ||
                kind == BlockKind::Enum || kind == BlockKind::Interface || member;
            const bool scene = kind == BlockKind::Scene || kind == BlockKind::SceneEnter ||
                kind == BlockKind::SceneUpdate || kind == BlockKind::SceneDraw || kind == BlockKind::SceneExit || kind == BlockKind::RunScenes ||
                kind == BlockKind::GoToScene || kind == BlockKind::StopScenes || kind == BlockKind::PushScene ||
                kind == BlockKind::PopScene || kind == BlockKind::SceneSuspend || kind == BlockKind::SceneResume ||
                kind == BlockKind::StartSceneTimer || kind == BlockKind::CancelSceneTimer;
            item->setDisabled(!sheet || (definition && !types && !module) || (member && symbols_.records.empty()) ||
                (scene && (types || module || functionSheet || testSheet)) || kind == BlockKind::Scene ||
                (isTestingBlock(kind) && !testSheet) ||
                (testSheet && (kind == BlockKind::Start || kind == BlockKind::Global ||
                               kind == BlockKind::Function || kind == BlockKind::Group)) ||
                (functionSheet && (kind == BlockKind::Start || kind == BlockKind::Global)) ||
                (sceneSheet && (kind == BlockKind::Start || kind == BlockKind::RunScenes)) ||
                (types && (kind == BlockKind::Start || kind == BlockKind::Global || kind == BlockKind::Function ||
                           kind == BlockKind::Group)) || (module && (kind == BlockKind::Start || kind == BlockKind::Group)));
        }
        return visible;
    };
    bool librariesVisible = false;
    bool blocksVisible = false;
    for (int row = 0; row < library_->topLevelItemCount(); ++row) {
        auto* item = library_->topLevelItem(row);
        if (item == libraryDivider_)
            continue;
        if (updateBranch(updateBranch, item, filter.isEmpty())) {
            if (row < library_->indexOfTopLevelItem(libraryDivider_))
                librariesVisible = true;
            else
                blocksVisible = true;
        }
    }
    libraryDivider_->setHidden(!librariesVisible || !blocksVisible);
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
        scope = symbolsAt(sources ? std::span<const Document>(*sources) : std::span(&document, 1), document.id, destination, resolvedCalls_);
    }
    if (token.startsWith(u"standard:")) {
        const auto name = token.sliced(9).toString().toStdString();
        if (const auto* builtin = findBuiltin(name))
            return LibraryEntry{callBlock(builtinCallable(*builtin))};
        return std::nullopt;
    }
    if (token.startsWith(u"call:")) {
        const auto identity = token.sliced(5).toString();
        const auto fields = identity.startsWith('[') ? QJsonDocument::fromJson(identity.toUtf8()).array() : QJsonArray{};
        if (identity.startsWith('[') && fields.size() != 3)
            return std::nullopt;
        auto name = fields.isEmpty() ? identity.toStdString() : fields.at(0).toString().toStdString();
        if (!configure)
            return LibraryEntry{Invoke{std::move(name), {}}};
        const auto targets = callableTargets(scope);
        const auto found = std::ranges::find_if(targets, [&](const Callable& call) {
            return call.target == name && (fields.isEmpty() || (text(call.documentId) == fields.at(1).toString() &&
                text(call.blockId) == fields.at(2).toString()));
        });
        if (found != targets.end())
            return LibraryEntry{callBlock(*found)};
        showStatus(tr("That function or receiver is outside the destination's scope."));
        return std::nullopt;
    }
    if (!token.startsWith(u"builtin:"))
        return std::nullopt;
    bool parsed = false;
    const auto kind = static_cast<BlockKind>(token.sliced(8).toInt(&parsed));
    if (!parsed || (isTestingBlock(kind) && sheet.document().kind != SheetKind::Tests))
        return std::nullopt;
    if (kind == BlockKind::Scene) {
        if (configure)
            showStatus(tr("Choose Project → Add Scene."));
        return std::nullopt;
    }
    if (kind == BlockKind::Start && sheet.document().kind == SheetKind::Scene)
        return std::nullopt;
    if (configure && (((kind == BlockKind::Break || kind == BlockKind::Continue) && !scope.inLoop) ||
                      ((kind == BlockKind::Return || kind == BlockKind::Unwrap) && !scope.inRoutine))) {
        showStatus(kind == BlockKind::Return || kind == BlockKind::Unwrap ? tr("Place the return block inside a function or method.") :
                   tr("Place Break or Continue inside a loop."));
        return std::nullopt;
    }
    if (configure && kind == BlockKind::RunScenes && !scope.inApplication) {
        showStatus(tr("Place Run Scenes inside On Application Start."));
        return std::nullopt;
    }
    if (configure && (kind == BlockKind::GoToScene || kind == BlockKind::StopScenes ||
        kind == BlockKind::PushScene || kind == BlockKind::PopScene) &&
        (scope.scenePhase != ScenePhase::Enter && scope.scenePhase != ScenePhase::Update)) {
        showStatus(tr("Change scenes from On Enter or On Update."));
        return std::nullopt;
    }
    if (configure && (kind == BlockKind::StartSceneTimer || kind == BlockKind::CancelSceneTimer) && !scope.scenePhase) {
        showStatus(tr("Place a scene timer inside a scene phase."));
        return std::nullopt;
    }
    if (kind == BlockKind::Condition)
        return LibraryEntry{Compare{"0", Comparison::Equal, "0"}, true};
    auto content = makeBlock(kind);
    if (!content)
        return std::nullopt;
    if (configure) {
        if (!scope.scenes.empty()) {
            if (auto* run = std::get_if<RunScenes>(&*content))
                run->initial = scope.scenes.front().name;
            else if (auto* move = std::get_if<GoToScene>(&*content))
                move->target = scope.scenes.front().name;
        }
    }
    const bool member = kind == BlockKind::Method || kind == BlockKind::Constructor || kind == BlockKind::Property;
    if (auto* method = std::get_if<Routine>(&*content); method && member) {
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
    if (auto* test = std::get_if<TestCase>(&*content)) {
        bool accepted = false;
        const auto name = QInputDialog::getText(this, tr("Add Test"), tr("Test name"), QLineEdit::Normal,
            {}, &accepted).trimmed();
        if (!accepted || name.isEmpty())
            return std::nullopt;
        test->name = name.toStdString();
    }
    if (std::holds_alternative<Record>(*content) || std::holds_alternative<Enum>(*content) ||
        std::holds_alternative<Interface>(*content) || std::holds_alternative<Routine>(*content))
        content = editDefinition(this, std::move(*content), scope, member);
    if (!content)
        return std::nullopt;
    if (auto* match = std::get_if<Match>(&*content)) {
        for (const auto& variable : scope.variables) {
            const auto name = typeName(variable.type);
            if (openMatchType(variable.type) || outcomeTypeName(name) ||
                std::ranges::find(scope.enums, name, &Enum::name) != scope.enums.end()) {
                match->subject = variable.name;
                break;
            }
        }
    }
    if (auto* event = std::get_if<EventAction>(&*content); event && event->operation == EventOperation::Subscribe) {
        const auto handlers = callableTargets(scope);
        const auto chosen = std::ranges::find_if(handlers, [](const Callable& handler) {
            return handler.signature.owner.empty() && handler.signature.result == DeclaredType{Type::Void} &&
                handler.signature.parameters.size() <= 1;
        });
        if (chosen != handlers.end())
            event->argument = chosen->target;
    }
    if (auto* arm = std::get_if<MatchArm>(&*content); arm && target && std::holds_alternative<Match>(target->content)) {
        const bool open = scope.matchType && openMatchType(*scope.matchType);
        auto options = matchPatterns(scope);
        for (const auto& child : target->children) {
            const auto pattern = text(std::get<MatchArm>(child.content).pattern);
            if (pattern == "_" && !open)
                options.clear();
            else
                options.removeAll(pattern);
        }
        if (open && options.isEmpty()) {
            const bool string = typeName(*scope.matchType) == "string";
            for (std::size_t index = 1; index <= target->children.size() + 1 && options.isEmpty(); ++index) {
                const auto candidate = string ? QStringLiteral("\"name%1\"").arg(index) : QString::number(index);
                if (std::ranges::none_of(target->children, [&](const Block& child) {
                    return text(std::get<MatchArm>(child.content).pattern) == candidate;
                }))
                    options.push_back(candidate);
            }
        }
        if (options.isEmpty() || (!open && scope.matchType && options == QStringList{"_"})) {
            showStatus(tr("The Match already covers every case."));
            return std::nullopt;
        }
        arm->pattern = options.front().toStdString();
        if (scope.matchType && casePayload(arm->pattern, *scope.matchType))
            arm->binding = arm->pattern == "Err" ? "error" : "value";
    }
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
    if ((callTarget_->isVisible() || sceneTarget_->isVisible()) && !argumentEditors_.empty()) {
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
    if (!sheet || debugging_)
        return;
    const auto* block = sheet->selectedBlock();
    std::string sceneOwner;
    if (!block && sheet->selectedSceneParameter(&sceneOwner))
        block = findBlock(sheet->document(), sceneOwner);
    if (const auto* test = block ? std::get_if<TestCase>(&block->content) : nullptr) {
        bool accepted = false;
        const auto name = QInputDialog::getText(this, tr("Rename Test"), tr("Test name"), QLineEdit::Normal,
            text(test->name), &accepted).trimmed();
        if (accepted && !name.isEmpty())
            sheet->editBlock(TestCase{name.toStdString()});
        return;
    }
    if (block && (std::holds_alternative<Record>(block->content) || std::holds_alternative<Routine>(block->content) ||
                  std::holds_alternative<Enum>(block->content) || std::holds_alternative<Interface>(block->content) ||
                  std::holds_alternative<Scene>(block->content))) {
        if (auto edited = editDefinition(this, block->content, symbols_)) {
            if (!sceneOwner.empty())
                sheet->selectBlock(sceneOwner);
            sheet->editBlock(std::move(*edited));
        }
    }
}

bool Window::renameScene(Sheet& sheet, const Block& block, const QString& requested)
{
    const auto name = requested.trimmed().toStdString();
    const auto old = std::get<Scene>(block.content).name;
    const auto blockId = block.id;
    if (old == name)
        return true;
    if (!validIdentifier(name)) {
        showStatus(tr("Enter a scene name using letters, digits, or underscores, starting with a letter or underscore."));
        return false;
    }
    auto sources = projectSources();
    if (!sources) {
        showStatus(sources.error());
        return false;
    }
    const auto duplicates = [&](const std::string& candidate) {
        std::size_t count = 0;
        for (const auto& document : sources->documents)
            for (const auto& [id, scene] : sceneOutline(document))
                if (scene == candidate)
                    ++count;
        return count;
    };
    if (duplicates(name)) {
        showStatus(tr("Scene names must be unique in the project."));
        return false;
    }
    const bool retarget = duplicates(old) == 1;

    struct Edit {
        QString path;
        QByteArray original;
        std::variant<Document, data::File> contents;
    };
    std::vector<Edit> edits;
    for (std::size_t i = 0; i < sources->documents.size(); ++i) {
        auto& document = sources->documents[i];
        const auto path = sources->paths[qsizetype(i)];
        if (std::ranges::none_of(project_.sheets, [&](const auto& file) { return sheetPath(file) == path; }))
            continue;
        bool changed = false;
        if (path == sheet.path()) {
            if (auto* definition = findBlock(document, blockId)) {
                std::get<Scene>(definition->content).name = name;
                changed = true;
            }
        }
        const auto updateTargets = [&](const auto& self, std::vector<Block>& blocks) -> void {
            for (auto& item : blocks) {
                if (auto* run = std::get_if<RunScenes>(&item.content); run && run->initial == old) {
                    run->initial = name;
                    changed = true;
                } else if (auto* go = std::get_if<GoToScene>(&item.content); go && go->target == old) {
                    go->target = name;
                    changed = true;
                }
                self(self, item.children);
            }
        };
        if (retarget)
            updateTargets(updateTargets, document.blocks);
        if (!changed)
            continue;
        QFile original(path);
        if (!original.open(QIODevice::ReadOnly)) {
            showStatus(original.errorString());
            return false;
        }
        const auto bytes = original.readAll();
        if (original.error() != QFile::NoError) {
            showStatus(original.errorString());
            return false;
        }
        document.importedModules.clear();
        edits.push_back({path, bytes, std::move(document)});
    }
    if (retarget) {
        for (const auto& entry : project_.dataFiles) {
            const auto path = sheetPath(entry);
            auto file = data::read(path);
            if (!file) {
                showStatus(file.error());
                return false;
            }
            bool changed = false;
            for (auto& table : file->tables) {
                if (table.kind == data::Kind::Tilemap && table.projection.room == text(old)) {
                    table.projection.room = text(name);
                    changed = true;
                } else if (table.kind == data::Kind::RoomObjects) {
                    const auto field = visualColumn(table, "room");
                    if (field >= 0)
                        for (auto& row : table.rows)
                            if (row[field] == text(old)) {
                                row[field] = text(name);
                                changed = true;
                            }
                }
            }
            if (!changed)
                continue;
            QFile original(path);
            if (!original.open(QIODevice::ReadOnly)) {
                showStatus(original.errorString());
                return false;
            }
            auto bytes = original.readAll();
            if (original.error() != QFile::NoError) {
                showStatus(original.errorString());
                return false;
            }
            edits.push_back({path, std::move(bytes), std::move(*file)});
        }
    }
    if (edits.empty())
        return false;
    for (std::size_t i = 0; i < edits.size(); ++i) {
        const auto& edit = edits[i];
        const auto result = std::visit([&](const auto& contents) {
            if constexpr (std::is_same_v<std::decay_t<decltype(contents)>, Document>)
                return storage::write(edit.path, contents);
            else
                return data::write(edit.path, contents);
        }, edit.contents);
        if (!result) {
            auto error = result.error();
            while (i > 0) {
                const auto& prior = edits[--i];
                if (const auto rollback = storage::writeBytes(prior.path, prior.original); !rollback)
                    error += '\n' + rollback.error();
            }
            showStatus(error);
            return false;
        }
    }
    for (auto& edit : edits)
        if (auto* document = std::get_if<Document>(&edit.contents))
            if (auto* tab = openTab(edit.path))
                tab->loadRefactoredDocument(std::move(*document));
    updateExplorer();
    updateProperties();
    showStatus(tr("Renamed scene to %1.").arg(text(name)));
    return true;
}

void Window::openScene(const QString& name)
{
    const auto sources = projectSources();
    if (sources) {
        for (const auto& document : sources->documents)
            for (const auto& block : document.blocks)
                if (const auto* scene = std::get_if<Scene>(&block.content); scene && text(scene->name) == name) {
                    showSource(text(document.id), text(block.id));
                    return;
                }
    }
    showStatus(sources ? tr("Scene %1 was not found.").arg(name) : sources.error());
}

void Window::findSceneReferences(const QString& name)
{
    const auto sources = projectSources();
    if (!sources) {
        showStatus(sources.error());
        return;
    }
    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("References to %1").arg(name));
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QTreeWidget(&dialog);
    list->setObjectName("sceneReferences");
    list->setRootIsDecorated(false);
    list->setHeaderLabels({tr("Sheet"), tr("Event"), tr("Action")});
    list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(list);
    for (std::size_t i = 0; i < sources->documents.size(); ++i) {
        const auto& document = sources->documents[i];
        const auto file = QFileInfo(sources->paths.at(qsizetype(i))).fileName();
        const auto scan = [&](const auto& self, const Block& block, QString event) -> void {
            if (std::holds_alternative<ApplicationStart>(block.content))
                event = tr("On Application Start");
            else if (const auto* scene = std::get_if<Scene>(&block.content))
                event = text(scene->name);
            else if (const auto* phase = std::get_if<ScenePhase>(&block.content))
                event += QStringLiteral(" · ") + tr(scenePhaseName(*phase));
            const auto* run = std::get_if<RunScenes>(&block.content);
            const auto* go = std::get_if<GoToScene>(&block.content);
            if ((run && text(run->initial) == name) || (go && text(go->target) == name)) {
                auto* row = new QTreeWidgetItem(list, {file, event, run ? tr("Run Scenes") : go->push ? tr("Push Scene") : tr("Go to Scene")});
                row->setData(0, Qt::UserRole, text(document.id));
                row->setData(0, Qt::UserRole + 1, text(block.id));
            }
            for (const auto& child : block.children)
                self(self, child, event);
        };
        for (const auto& block : document.blocks)
            scan(scan, block, {});
    }
    if (list->topLevelItemCount() == 0)
        layout->addWidget(new QLabel(tr("No scene transitions target this scene."), &dialog));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(list, &QTreeWidget::itemActivated, &dialog, [&](QTreeWidgetItem* item) {
        showSource(item->data(0, Qt::UserRole).toString(), item->data(0, Qt::UserRole + 1).toString());
        dialog.accept();
    });
    layout->addWidget(buttons);
    dialog.resize(QSize(640, 350).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
    dialog.exec();
}

void Window::runFromScene(const QString& path, const QString& block)
{
    commitProperties();
    const auto sources = projectSources();
    if (!sources) {
        showStatus(sources.error());
        return;
    }
    const auto index = sources->paths.indexOf(path);
    if (index < 0)
        return;
    const auto& document = sources->documents[index];
    const auto selected = std::ranges::find_if(document.blocks, [&](const Block& candidate) {
        return std::holds_alternative<Scene>(candidate.content) && (block.isEmpty() || text(candidate.id) == block);
    });
    if (selected == document.blocks.end())
        return;
    const auto& scene = std::get<Scene>(selected->content);
    RunScenes preview{scene.name};
    bool temporarySaves = QSettings().value("run/previewTemporarySaves", true).toBool();
    {
        StudioDialog dialog(this);
        dialog.setObjectName("scenePreviewDialog");
        dialog.setWindowTitle(tr("Run from %1").arg(text(scene.name)));
        auto* layout = new QVBoxLayout(&dialog);
        auto* form = new QFormLayout;
        layout->addLayout(form);
        SheetSymbols scope;
        for (const auto& source : sources->documents)
            if (std::ranges::any_of(source.blocks, [](const Block& entry) {
                    return std::holds_alternative<ApplicationStart>(entry.content);
                })) {
                scope = symbolsAt(sources->documents, source.id, {});
                break;
            }
        std::vector<ExpressionEdit*> fields;
        for (const auto& parameter : scene.parameters) {
            auto* editor = new ExpressionEdit(&dialog);
            editor->setObjectName(QStringLiteral("scenePreviewArgument%1").arg(fields.size()));
            auto choices = choicesFor(scope, &parameter.type);
            if (parameter.name == "spawn" && parameter.type == DeclaredType{Type::String})
                choices = sceneSpawnChoices(scene.name) + choices;
            editor->setChoices(choices, {}, QString::fromUtf8(typeName(parameter.type)));
            auto* choose = editor->addAction(icon(Icon::Chevron), QLineEdit::TrailingPosition);
            choose->setToolTip(tr("Choose a value"));
            connect(choose, &QAction::triggered, editor, &ExpressionEdit::chooseValue);
            if (parameter.initializer)
                editor->setPlaceholderText(tr("Default: %1").arg(text(*parameter.initializer)));
            form->addRow(QStringLiteral("%1 (%2)").arg(text(parameter.name), QString::fromUtf8(typeName(parameter.type))), editor);
            fields.push_back(editor);
        }
        auto* isolated = new QCheckBox(tr("Use temporary saves"), &dialog);
        isolated->setObjectName("scenePreviewTemporarySaves");
        isolated->setChecked(temporarySaves);
        layout->addWidget(isolated);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        auto* run = buttons->button(QDialogButtonBox::Ok);
        run->setText(tr("Run"));
        const auto update = [&] {
            bool complete = true;
            for (std::size_t i = 0; i < fields.size(); ++i)
                complete &= scene.parameters[i].initializer.has_value() || !fields[i]->text().trimmed().isEmpty();
            run->setEnabled(complete);
        };
        for (auto* field : fields)
            connect(field, &QLineEdit::textChanged, &dialog, update);
        update();
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog.resize(QSize(500, dialog.sizeHint().height()).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
        if (dialog.exec() != QDialog::Accepted)
            return;
        temporarySaves = isolated->isChecked();
        for (const auto* field : fields)
            preview.arguments.push_back(field->text().trimmed().toStdString());
    }
    startRun(false, false, &preview, temporarySaves, true);
}

QStringList Window::sceneSpawnChoices(std::string_view scene) const
{
    QStringList spawns;
    const auto name = text(scene);
    for (const auto& entry : project_.dataFiles) {
        const auto file = data::read(sheetPath(entry));
        if (!file)
            continue;
        for (const auto& table : file->tables) {
            if (table.kind != data::Kind::RoomObjects)
                continue;
            const auto columnIndex = [&](const QString& column) {
                return std::ranges::find(table.columns, column, &data::Column::name) - table.columns.begin();
            };
            const auto room = columnIndex("room");
            const auto kind = columnIndex("kind");
            const auto key = columnIndex(table.key);
            for (const auto& row : table.rows)
                if (row.value(room) == name && row.value(kind) == "spawn") {
                    const auto encoded = QJsonDocument(QJsonArray{row.value(key)}).toJson(QJsonDocument::Compact);
                    spawns.push_back(QString::fromUtf8(encoded.sliced(1, encoded.size() - 2)));
                }
        }
    }
    spawns.removeDuplicates();
    return spawns;
}

bool Window::dataDefinition(const Block& block, bool navigate)
{
    std::optional<std::pair<std::string, std::string>> reference;
    const auto collect = [&](const auto& self, const Syntax& expression) -> void {
        if (reference)
            return;
        if (expression.kind == SyntaxKind::Call && expression.children.size() > 1 &&
            expression.children[1].kind == SyntaxKind::String) {
            const auto call = syntaxName(expression.children.front());
            const auto candidate = std::ranges::find(calls_, call, &Callable::target);
            if (candidate != calls_.end() && !candidate->library.empty() &&
                candidate->signature.nativeSymbol.empty() && !candidate->signature.nativeCategory.empty())
                reference = {call, expression.children[1].text};
        }
        for (const auto& child : expression.children)
            self(self, child);
    };
    if (const auto* call = std::get_if<Invoke>(&block.content)) {
        if (!call->arguments.empty())
            if (const auto key = parseExpression(call->arguments.front()); key && key->kind == SyntaxKind::String)
                reference = {call->target, key->text};
    } else if (const auto* local = std::get_if<Local>(&block.content)) {
        if (const auto expression = parseExpression(local->declaration.initializer))
            collect(collect, *expression);
    }
    if (!reference)
        return false;
    const auto callable = std::ranges::find(calls_, reference->first, &Callable::target);
    if (callable == calls_.end() || callable->signature.nativeCategory.empty() ||
        callable->signature.firstArgumentChoices.empty() || !callable->signature.nativeSymbol.empty())
        return false;
    const auto tableName = text(callable->signature.nativeCategory);
    for (const auto& entry : project_.dataFiles) {
        const auto path = sheetPath(entry);
        const auto file = data::read(path);
        if (!file || file->id != text(callable->documentId))
            continue;
        const auto table = std::ranges::find(file->tables, tableName, &data::Table::name);
        if (table == file->tables.end())
            return false;
        const auto key = std::ranges::find(table->columns, table->key, &data::Column::name);
        if (key == table->columns.end())
            return false;
        const auto index = key - table->columns.begin();
        const auto row = std::ranges::find_if(table->rows, [&](const QStringList& fields) {
            return fields.value(index) == text(reference->second);
        });
        if (navigate)
            openData(path, tableName, row == table->rows.end() ? -1 : int(row - table->rows.begin()));
        return true;
    }
    return false;
}

void Window::goToDefinition()
{
    const auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    if (block) {
        if (const auto* run = std::get_if<RunScenes>(&block->content)) {
            openScene(text(run->initial));
            return;
        }
        if (const auto* go = std::get_if<GoToScene>(&block->content)) {
            openScene(text(go->target));
            return;
        }
    }
    if (block && dataDefinition(*block, true))
        return;
    const auto* invoke = block ? std::get_if<Invoke>(&block->content) : nullptr;
    if (!invoke)
        return;
    if (const auto* resolved = selectedCall()) {
        showSource(text(resolved->definition.documentId), text(resolved->definition.blockId));
        return;
    }
    const auto expression = parseExpression(invoke->target);
    const auto target = std::ranges::find(calls_, expression ? syntaxName(*expression) : invoke->target, &Callable::target);
    if (target != calls_.end())
        showSource(text(target->documentId), text(target->blockId));
}

void Window::editConstruction()
{
    auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    const auto* local = block ? std::get_if<Local>(&block->content) : nullptr;
    const auto* declaration = local ? &local->declaration : block ? std::get_if<Global>(&block->content) : nullptr;
    if (!declaration || debugging_)
        return;
    const auto found = recordForType(symbols_, typeName(declaration->type));
    if (!found)
        return;
    const auto record = *found;
    auto updated = *declaration;
    QStringList existingArguments;
    if (const auto initializer = parseExpression(declaration->initializer);
        initializer && initializer->kind == SyntaxKind::Call &&
        syntaxName(initializer->children.front()) ==
            (typeApplication(record.name) ? typeApplication(record.name)->name : std::string_view(record.name))) {
        for (const auto& argument : std::span(initializer->children).subspan(1))
            existingArguments.push_back(QString::fromUtf8(argument.extent).trimmed());
    }
    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("Construct %1").arg(text(record.name)));
    auto* layout = new QVBoxLayout(&dialog);
    auto* scroll = new QScrollArea(&dialog);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto* contents = new QWidget(scroll);
    scroll->setWidget(contents);
    layout->addWidget(scroll, 1);
    auto* form = new QFormLayout(contents);
    form->setContentsMargins(0, 0, 8, 0);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    std::vector<ExpressionEdit*> inputs;
    for (const auto& field : record.fields) {
        auto* editor = new ExpressionEdit(contents);
        editor->setEditorPreferences(editorPreferences_);
        editor->setObjectName(QStringLiteral("constructorArgument%1").arg(inputs.size()));
        if (inputs.size() < static_cast<std::size_t>(existingArguments.size()))
            editor->setText(existingArguments.at(inputs.size()));
        editor->setChoices(choicesFor(symbols_, &field.type), argumentCompletions_);
        editor->setPlaceholderText(field.initializer ? tr("Default: %1").arg(text(*field.initializer)) : tr("Required"));
        form->addRow(QStringLiteral("%1: %2").arg(text(field.name), QString::fromUtf8(typeName(field.type))), editor);
        inputs.push_back(editor);
    }
    auto* message = new QLabel(&dialog);
    message->setWordWrap(true);
    layout->addWidget(message);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QStringList values;
        std::size_t count = inputs.size();
        while (count > 0 && record.fields[count - 1].initializer && inputs[count - 1]->text().trimmed().isEmpty())
            --count;
        for (std::size_t index = 0; index < count; ++index) {
            const auto value = inputs[index]->text().trimmed();
            if (value.isEmpty()) {
                message->setText(tr("Enter %1. Only trailing arguments with defaults can be omitted.").arg(text(record.fields[index].name)));
                inputs[index]->setFocus();
                return;
            }
            values.push_back(value);
        }
        updated.initializer = QStringLiteral("%1(%2)").arg(text(record.name), values.join(", ")).toStdString();
        dialog.accept();
    });
    const auto available = dialog.screen()->availableGeometry().size() * 0.9;
    const auto preferredHeight = std::clamp(contents->sizeHint().height() + buttons->sizeHint().height() + 58, 175, 510);
    dialog.resize(QSize(580, preferredHeight).boundedTo(available));
    if (dialog.exec() == QDialog::Accepted)
        sheet->editBlock(local ? BlockContent(Local{std::move(updated)}) : BlockContent(std::move(updated)));
}

QAction* Window::addExpressionButton(ExpressionEdit& editor, QToolButton* button)
{
    editor.setEditorPreferences(editorPreferences_);
    auto* action = new QAction(icon(Icon::Function), tr("Edit expression visually"), &editor);
    if (button) {
        button->setDefaultAction(action);
        button->setAccessibleName(action->text());
    } else {
        editor.addAction(action, QLineEdit::TrailingPosition);
    }
    connect(action, &QAction::triggered, &editor, [this, &editor] {
        auto* sheet = currentSheet();
        if (!sheet || debugging_)
            return;
        const auto selection = sheet->selectedId();
        editInlineExpression(&editor, editor.mapToGlobal(editor.rect().bottomLeft()), theme_, editor.text(),
            editor.symbols(), editor.calls(), [this, field = QPointer(&editor), tab = QPointer(sheet), selection](const QString& value) {
                if (field && tab && currentSheet() == tab && tab->selectedId() == selection) {
                    field->setText(value);
                    commitProperties();
                }
            }, editorPreferences_);
    });
    return action;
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
    liveDiagnosticText_ = new QLabel(panel);
    liveDiagnosticText_->setObjectName("liveExpressionDiagnostic");
    liveDiagnosticText_->setWordWrap(true);
    liveDiagnosticText_->setTextFormat(Qt::PlainText);
    inspector->addWidget(liveDiagnosticText_);
    inspectorFields_ = new QWidget(panel);
    auto* group = new QVBoxLayout(inspectorFields_);
    group->setContentsMargins(0, 3, 0, 0);
    group->setSpacing(6);
    const auto addHeading = [](QVBoxLayout& layout, QWidget& parent, QWidget& content, const QString& title) {
        auto* heading = new QToolButton(&parent);
        heading->setObjectName("inspectorGroupTitle");
        heading->setText(title);
        heading->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        heading->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        heading->setCheckable(true);
        heading->setChecked(true);
        heading->setArrowType(Qt::DownArrow);
        layout.addWidget(heading);
        layout.addWidget(&content);
        connect(heading, &QToolButton::toggled, &content, [heading, &content](bool open) {
            heading->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
            content.setVisible(open);
        });
        return heading;
    };
    auto* formBody = new QWidget(inspectorFields_);
    inspectorGroupTitle_ = addHeading(*group, *inspectorFields_, *formBody, {});
    properties_ = new QFormLayout(formBody);
    properties_->setContentsMargins(8, 0, 2, 0);
    properties_->setHorizontalSpacing(9);
    properties_->setVerticalSpacing(6);
    properties_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    inspector->addWidget(inspectorFields_);
    const auto section = [&](const QString& title, QWidget*& widget) {
        widget = new QWidget(panel);
        auto* layout = new QVBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(5);
        auto* content = new QWidget(widget);
        addHeading(*layout, *widget, *content, title);
        auto* fields = new QFormLayout(content);
        fields->setContentsMargins(8, 0, 2, 0);
        fields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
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
    blockAccent_ = new QComboBox(blockDetails_);
    blockAccent_->setObjectName("blockAccent");
    blockAccent_->addItem(tr("Default"), QString{});
    const auto addAccent = [this](const QString& name, const QString& color) {
        QPixmap swatch(14, 14);
        swatch.fill(QColor(color));
        blockAccent_->addItem(QIcon(swatch), name, color);
    };
    addAccent(tr("Blue"), "#3589d4");
    addAccent(tr("Green"), "#248c53");
    addAccent(tr("Amber"), "#c8791e");
    addAccent(tr("Purple"), "#9553d2");
    addAccent(tr("Rose"), "#c54e75");
    details->addRow(tr("Color"), blockAccent_);
    blockBadge_ = new QComboBox(blockDetails_);
    blockBadge_->setObjectName("blockBadge");
    blockBadge_->addItem(tr("Default"), QString{});
    const QStringList badgeLabels{tr("Number"), tr("Text"), tr("Boolean"), tr("Console"), tr("Function"), tr("Collection")};
    for (std::size_t i = 0; i < blockBadges.size(); ++i)
        blockBadge_->addItem(icon(blockBadges[i].second), badgeLabels.at(i), QString::fromUtf8(blockBadges[i].first));
    details->addRow(tr("Icon"), blockBadge_);
    const auto saveDetails = [this] {
        if (auto* sheet = currentSheet(); sheet && !debugging_)
            sheet->editDetails(blockEnabled_->isChecked(), blockInverted_->isChecked(),
                blockDescription_->text().toStdString(), blockNotes_->text().toStdString(),
                blockAccent_->currentData().toString().toStdString(), blockBadge_->currentData().toString().toStdString());
    };
    connect(blockEnabled_, &QCheckBox::clicked, this, saveDetails);
    connect(blockInverted_, &QCheckBox::clicked, this, saveDetails);
    connect(blockDescription_, &QLineEdit::editingFinished, this, saveDetails);
    connect(blockNotes_, &QLineEdit::editingFinished, this, saveDetails);
    connect(blockAccent_, &QComboBox::activated, this, saveDetails);
    connect(blockBadge_, &QComboBox::activated, this, saveDetails);
    inspector->addStretch();
    name_ = new QLineEdit(panel);
    name_->setObjectName("globalName");
    type_ = new QComboBox(panel);
    type_->setObjectName("globalType");
    type_->setEditable(true);
    type_->setInsertPolicy(QComboBox::NoInsert);

    operation_ = new QComboBox(panel);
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
    valueExpression_ = addExpressionButton(*static_cast<ExpressionEdit*>(value_));
    rightExpression_ = addExpressionButton(*static_cast<ExpressionEdit*>(right_));
    addExpressionButton(*static_cast<ExpressionEdit*>(step_));
    declareCallResult_ = new QCheckBox(tr("Create local variable"), panel);
    declareCallResult_->setObjectName("declareCallResult");
    declareCallResult_->setToolTip(tr("Declare a local variable using the callable’s return type."));
    properties_->addRow(declareCallResult_);
    connect(declareCallResult_, &QCheckBox::clicked, this, [this](bool checked) {
        if (debugging_ || updatingProperties_)
            return;
        auto* sheet = currentSheet();
        const auto* block = sheet ? sheet->selectedBlock() : nullptr;
        const auto* call = block ? std::get_if<Invoke>(&block->content) : nullptr;
        if (!call)
            return;
        auto updated = *call;
        updated.declareResult = checked;
        updated.destination.clear();
        if (checked) {
            updated.destination = "result";
            for (int suffix = 2; std::ranges::find(symbols_.variables, updated.destination, &Parameter::name) != symbols_.variables.end(); ++suffix)
                updated.destination = "result" + std::to_string(suffix);
        }
        sheet->editBlock(std::move(updated));
    });
    properties_->addRow(tr("Name"), name_);
    properties_->addRow(tr("Type"), type_);
    constant_ = new QCheckBox(tr("Constant"), panel);
    constant_->setObjectName("variableConstant");
    properties_->addRow(constant_);
    connect(constant_, &QCheckBox::clicked, this, &Window::commitProperties);
    casePattern_ = new QComboBox(panel);
    casePattern_->setEditable(true);
    casePattern_->setInsertPolicy(QComboBox::NoInsert);
    casePattern_->setObjectName("matchPattern");
    properties_->addRow(tr("Pattern"), casePattern_);
    connect(casePattern_, &QComboBox::activated, this, &Window::commitProperties);
    connect(casePattern_->lineEdit(), &QLineEdit::editingFinished, this, &Window::commitProperties);
    sceneTarget_ = new QComboBox(panel);
    sceneTarget_->setObjectName("sceneTarget");
    properties_->addRow(tr("Scene"), sceneTarget_);
    connect(sceneTarget_, &QComboBox::activated, this, &Window::commitProperties);
    sceneParameterType_ = new QLabel(panel);
    sceneParameterType_->setObjectName("sceneParameterType");
    sceneParameterDefault_ = new QLabel(panel);
    sceneParameterDefault_->setObjectName("sceneParameterDefault");
    for (auto* label : {sceneParameterType_, sceneParameterDefault_}) {
        label->setTextFormat(Qt::PlainText);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setWordWrap(true);
    }
    properties_->addRow(tr("Type"), sceneParameterType_);
    properties_->addRow(tr("Default"), sceneParameterDefault_);
    properties_->addRow(valueLabel_, value_);
    repeatSceneTimer_ = new QCheckBox(tr("Repeat after elapsed"), panel);
    repeatSceneTimer_->setObjectName("repeatSceneTimer");
    properties_->addRow(repeatSceneTimer_);
    connect(repeatSceneTimer_, &QCheckBox::clicked, this, &Window::commitProperties);
    expectedType_ = new QLabel(panel);
    expectedType_->setObjectName("expectedExpressionType");
    expectedType_->setWordWrap(true);
    properties_->addRow(expectedType_);
    properties_->addRow(tr("Operator"), operation_);
    properties_->addRow(tr("Right value"), right_);
    properties_->addRow(tr("Step"), step_);
    callTarget_ = new QComboBox(panel);
    callTarget_->setObjectName("callTarget");
    callTarget_->setEditable(true);
    callTarget_->setInsertPolicy(QComboBox::NoInsert);
    properties_->addRow(tr("Callable"), callTarget_);
    namedCallArguments_ = new QCheckBox(tr("Bind arguments by name"), panel);
    namedCallArguments_->setObjectName("namedCallArguments");
    namedCallArguments_->setToolTip(tr("Keep argument values matched to parameter names. Leave an optional field empty to use its default."));
    properties_->addRow(namedCallArguments_);
    connect(namedCallArguments_, &QCheckBox::clicked, this, &Window::commitProperties);
    resolvedSignature_ = new QLabel(panel);
    resolvedSignature_->setObjectName("resolvedCallSignature");
    resolvedSignature_->setWordWrap(true);
    resolvedSignature_->setTextFormat(Qt::PlainText);
    properties_->addRow(resolvedSignature_);
    typeArguments_ = new QPushButton(tr("Choose Type Arguments…"), panel);
    typeArguments_->setObjectName("callTypeArguments");
    properties_->addRow(typeArguments_);
    connect(typeArguments_, &QPushButton::clicked, this, &Window::editCallTypeArguments);
    argumentPanel_ = new QWidget(panel);
    arguments_ = new QFormLayout(argumentPanel_);
    arguments_->setContentsMargins(0, 0, 0, 0);
    arguments_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    properties_->addRow(argumentPanel_);
    definition_ = new QPushButton(tr("Edit Definition"), panel);
    properties_->addRow(definition_);
    construct_ = new QPushButton(panel);
    construct_->setObjectName("constructValue");
    properties_->addRow(construct_);
    connect(construct_, &QPushButton::clicked, this, &Window::editConstruction);
    exported_ = new QCheckBox(tr("Export from module"), panel);
    exported_->setObjectName("exportModuleSymbol");
    properties_->addRow(exported_);
    connect(exported_, &QCheckBox::clicked, this, [this](bool checked) {
        if (auto* sheet = currentSheet())
            sheet->setExported(checked);
    });
    goToDefinition_ = new QPushButton(tr("Go to Definition"), panel);
    goToDefinition_->setObjectName("goToDefinition");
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

const ResolvedCall* Window::selectedCall() const
{
    const auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    if (!block || !std::holds_alternative<Invoke>(block->content))
        return nullptr;
    const auto found = std::ranges::find_if(resolvedCalls_, [&](const ResolvedCall& call) {
        return call.location.documentId == sheet->document().id && call.location.blockId == block->id;
    });
    return found == resolvedCalls_.end() ? nullptr : &*found;
}

void Window::editCallTypeArguments()
{
    auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    const auto* invocation = block ? std::get_if<Invoke>(&block->content) : nullptr;
    if (!invocation || debugging_)
        return;
    const auto parsed = parseExpression(invocation->target);
    if (!parsed)
        return;
    const auto name = syntaxName(*parsed);
    const auto candidate = std::ranges::find_if(calls_, [&](const Callable& item) {
        return item.target == name && !item.signature.typeParameters.empty();
    });
    if (candidate == calls_.end())
        return;
    auto updated = *invocation;
    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("Type Arguments for %1").arg(text(name)));
    auto* form = new QFormLayout(&dialog);
    std::vector<QComboBox*> choices;
    for (const auto& parameter : candidate->signature.typeParameters) {
        auto* input = new QComboBox(&dialog);
        input->setEditable(true);
        addTypes(*input, symbols_);
        if (choices.size() < parsed->typeArguments.size())
            input->setCurrentText(QString::fromUtf8(parsed->typeArguments[choices.size()]));
        else
            input->setCurrentText({});
        form->addRow(parameter.constraint.empty() ? text(parameter.name) :
            QStringLiteral("%1 · %2").arg(text(parameter.name), text(parameter.constraint)), input);
        choices.push_back(input);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* infer = buttons->addButton(tr("Infer from arguments"), QDialogButtonBox::ResetRole);
    form->addRow(buttons);
    connect(infer, &QPushButton::clicked, &dialog, [&] {
        updated.target = name;
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QStringList values;
        for (auto* choice : choices) {
            if (choice->currentText().trimmed().isEmpty()) {
                choice->setFocus();
                return;
            }
            values.push_back(choice->currentText().trimmed());
        }
        updated.target = QStringLiteral("%1::<%2>").arg(text(name), values.join(", ")).toStdString();
        dialog.accept();
    });
    dialog.resize(QSize(520, dialog.sizeHint().height()).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
    if (dialog.exec() == QDialog::Accepted)
        sheet->editBlock(std::move(updated));
}

void Window::updateInvocation(const Invoke* call, const RunScenes* run, const GoToScene* go)
{
    properties_->setRowVisible(namedCallArguments_, false);
    argumentSourceSlots_.clear();
    properties_->setRowVisible(callTarget_, call != nullptr);
    properties_->setRowVisible(resolvedSignature_, false);
    properties_->setRowVisible(typeArguments_, false);
    if (!call && !run && !go) {
        properties_->setRowVisible(argumentPanel_, false);
        return;
    }
    const auto& target = call ? call->target : run ? run->initial : go->target;
    const auto& values = call ? call->arguments : run ? run->arguments : go->arguments;
    std::vector<Parameter> parameters;
    auto candidate = calls_.end();
    if (call) {
        QStringList names;
        for (const auto& item : calls_)
            names.push_back(text(item.target));
        for (const auto& builtin : builtins)
            names.push_back(QString::fromUtf8(builtin.name));
        names.removeDuplicates();
        updateChoices(*callTarget_, names, text(call->target));

        const auto syntax = parseExpression(call->target);
        const auto base = syntax ? syntaxName(*syntax) : call->target;
        candidate = std::ranges::find(calls_, base, &Callable::target);
        const auto* resolved = selectedCall();
        if (resolved) {
            parameters = resolved->parameters;
            resolvedSignature_->setText(callableSignature({resolved->name, Routine{{}, {}, resolved->result, parameters}, {}, {}}));
            properties_->setRowVisible(resolvedSignature_, true);
        } else if (candidate != calls_.end()) {
            parameters = candidate->signature.parameters;
            resolvedSignature_->setText(callableSignature(*candidate));
            properties_->setRowVisible(resolvedSignature_, true);
        } else if (const auto* builtin = findBuiltin(call->target)) {
            parameters = builtinCallable(*builtin).signature.parameters;
        }
        properties_->setRowVisible(typeArguments_, std::ranges::any_of(calls_, [&](const Callable& item) {
            return item.target == base && !item.signature.typeParameters.empty();
        }));
    } else if (const auto scene = std::ranges::find(symbols_.scenes, target, &Scene::name); scene != symbols_.scenes.end()) {
        parameters = scene->parameters;
    }
    if (call) {
        const bool hasSignature = !parameters.empty() && std::ranges::all_of(parameters, [](const Parameter& parameter) {
            return !parameter.name.empty();
        });
        properties_->setRowVisible(namedCallArguments_, hasSignature);
        namedCallArguments_->setChecked(!call->argumentNames.empty());
        for (std::size_t i = 0; i < values.size(); ++i) {
            const auto name = i < call->argumentNames.size() ? call->argumentNames[i] : std::string{};
            const auto found = std::ranges::find(parameters, name, &Parameter::name);
            auto slot = name.empty() ? i : static_cast<std::size_t>(found - parameters.begin());
            if (slot >= parameters.size() || std::ranges::find(argumentSourceSlots_, slot) != argumentSourceSlots_.end()) {
                slot = parameters.size();
                parameters.push_back({name, Type::Void});
            }
            argumentSourceSlots_.push_back(slot);
        }
    } else {
        while (parameters.size() < values.size())
            parameters.push_back({{}, Type::Void});
    }
    properties_->setRowVisible(argumentPanel_, !parameters.empty());

    const auto editorTarget = call ? target : "scene:" + target;
    if (argumentTarget_ != editorTarget || argumentParameters_ != parameters) {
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
        argumentTarget_ = editorTarget;
        argumentParameters_ = parameters;
        for (std::size_t index = 0; index < parameters.size(); ++index) {
            auto* row = new QWidget(argumentPanel_);
            auto* controls = new QHBoxLayout(row);
            controls->setContentsMargins(0, 0, 0, 0);
            controls->setSpacing(4);
            auto* field = new QComboBox(row);
            field->setObjectName(QStringLiteral("callArgument%1").arg(index));
            field->setEditable(true);
            field->setLineEdit(new ExpressionEdit(field));
            field->setCompleter(nullptr);
            field->setInsertPolicy(QComboBox::NoInsert);
            field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            const auto& parameter = parameters[index];
            const auto label = parameter.name.empty() ? tr("Argument %1").arg(index + 1) :
                QStringLiteral("%1 (%2)").arg(text(parameter.name), QString::fromUtf8(typeName(parameter.type)));
            controls->addWidget(field, 1);
            auto* expression = new QToolButton(row);
            expression->setObjectName(QStringLiteral("callArgumentExpression%1").arg(index));
            expression->setIconSize(QSize(16, 16));
            expression->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::MinimumExpanding);
            controls->addWidget(expression);
            arguments_->addRow(label, row);
            connect(field, &QComboBox::activated, this, &Window::commitProperties);
            connect(field->lineEdit(), &QLineEdit::editingFinished, this, &Window::commitProperties);
            argumentEditors_.push_back(field);
            addExpressionButton(*static_cast<ExpressionEdit*>(field->lineEdit()), expression);
        }
    }
    for (std::size_t index = 0; index < argumentEditors_.size(); ++index) {
        const auto& parameter = parameters[index];
        auto options = choicesFor(symbols_, parameter.name.empty() ? nullptr : &parameter.type);
        if (index == 0 && candidate != calls_.end())
            for (const auto& choice : candidate->signature.firstArgumentChoices)
                options.push_back(text(choice));
        if (call && typeName(parameter.type) == "string")
            options.append(assetChoices(target, parameter));
        if (!call && parameter.name == "spawn" && parameter.type == DeclaredType{Type::String})
            options = sceneSpawnChoices(target) + options;
        const auto source = call ? static_cast<std::size_t>(std::ranges::find(argumentSourceSlots_, index) -
            argumentSourceSlots_.begin()) : index;
        const auto value = source < values.size() ? text(values[source]) : QString{};
        updateChoices(*argumentEditors_[index], options, value);
        argumentEditors_[index]->lineEdit()->setPlaceholderText(parameter.initializer ?
            tr("Default: %1").arg(text(*parameter.initializer)) : QString{});
        static_cast<ExpressionEdit*>(argumentEditors_[index]->lineEdit())->setChoices(options, argumentCompletions_,
            parameter.name.empty() ? QString{} : QString::fromUtf8(typeName(parameter.type)));
    }
}

void Window::updateProperties()
{
    const QScopedValueRollback updating(updatingProperties_, true);
    auto* sheet = currentSheet();
    const auto* block = sheet ? sheet->selectedBlock() : nullptr;
    std::string sceneOwner;
    const auto* sceneParameter = sheet ? sheet->selectedSceneParameter(&sceneOwner) : nullptr;
    if (sheet) {
        const auto sources = sourceDocuments();
        const auto& document = sheet->document();
        const auto& id = block ? block->id : sceneOwner;
        symbols_ = symbolsAt(sources ? std::span<const Document>(*sources) : std::span(&document, 1), document.id, id, resolvedCalls_);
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
    const auto* test = block ? std::get_if<TestCase>(&block->content) : nullptr;
    const auto* assertion = block ? std::get_if<Assertion>(&block->content) : nullptr;
    const bool near = assertion && assertion->kind == AssertionKind::Near;
    const bool expectedValue = assertion && (near || assertion->kind == AssertionKind::Equal);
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
    const auto* scene = block ? std::get_if<Scene>(&block->content) : nullptr;
    const auto* phase = block ? std::get_if<ScenePhase>(&block->content) : nullptr;
    const auto* runScenes = block ? std::get_if<RunScenes>(&block->content) : nullptr;
    const auto* goToScene = block ? std::get_if<GoToScene>(&block->content) : nullptr;
    const auto* pop = block ? std::get_if<PopScene>(&block->content) : nullptr;
    const auto* timer = block ? std::get_if<SceneTimer>(&block->content) : nullptr;
    const auto* cancelTimer = block ? std::get_if<CancelSceneTimer>(&block->content) : nullptr;
    const auto destination = goToScene ? std::ranges::find(symbols_.scenes, goToScene->target, &Scene::name) : symbols_.scenes.end();
    const std::string returned = goToScene && goToScene->push && destination != symbols_.scenes.end() &&
        destination->result != DeclaredType{Type::Void} ? "Optional<" + std::string(typeName(destination->result)) + ">" : "";
    const auto* routine = block ? std::get_if<Routine>(&block->content) : nullptr;
    const auto* record = block ? std::get_if<Record>(&block->content) : nullptr;
    const auto* contract = block ? std::get_if<Interface>(&block->content) : nullptr;
    const auto* call = block ? std::get_if<Invoke>(&block->content) : nullptr;
    const auto* ret = block ? std::get_if<Return>(&block->content) : nullptr;
    const auto* unwrap = block ? std::get_if<Unwrap>(&block->content) : nullptr;
    const auto* event = block ? std::get_if<EventAction>(&block->content) : nullptr;
    const bool emits = event && event->operation == EventOperation::Emit;
    const auto* condition = block ? std::get_if<If>(&block->content) : nullptr;
    const auto* elseIf = block ? std::get_if<ElseIf>(&block->content) : nullptr;
    const auto* match = block ? std::get_if<Match>(&block->content) : nullptr;
    const auto* arm = block ? std::get_if<MatchArm>(&block->content) : nullptr;
    auto callName = call ? call->target : std::string{};
    if (const auto parsed = call ? parseExpression(callName) : std::unexpected(std::string{}); parsed)
        callName = syntaxName(*parsed);
    const auto callSignature = std::ranges::find(calls_, callName, &Callable::target);
    const auto* builtin = call ? findBuiltin(callName) : nullptr;
    const auto* resolved = call ? selectedCall() : nullptr;
    const auto resultType = resolved ? typeName(resolved->result) : builtin ? builtin->result :
        callSignature != calls_.end() ? typeName(callSignature->signature.result) : std::string_view{};
    const bool canDeclareResult = call && !resultType.empty() && resultType != "void";
    const bool declareResult = call && call->declareResult;
    const bool storeResult = call && (canDeclareResult || declareResult || !call->destination.empty());
    properties_->setRowVisible(declareCallResult_, canDeclareResult || declareResult);
    declareCallResult_->setChecked(declareResult);
    const bool updateValue = update && update->operation != AssignmentOperation::Toggle && update->operation != AssignmentOperation::Reset;
    const auto caseType = arm && symbols_.matchType ? casePayload(arm->pattern, *symbols_.matchType) : std::nullopt;
    const bool bindingVisible = arm && (caseType || !symbols_.matchType || !arm->binding.empty());
    const bool valueVisible = declaration || comment || print || assertion || comparison || assignment || updateValue ||
        repeat || whileLoop || each || collectionValue || ret || unwrap || condition || elseIf || counted || match || event ||
        timer || (pop && symbols_.sceneResult);

    properties_->setRowVisible(operation_, comparison != nullptr);
    properties_->setRowVisible(right_, comparison || each || collectionIndex || counted || emits || expectedValue);
    properties_->setRowVisible(step_, counted || near);
    qobject_cast<QLabel*>(properties_->labelForField(step_))->setText(near ? tr("Tolerance") : tr("Step"));
    properties_->setRowVisible(name_, declaration || assignment || update || repeat || each || collection ||
        section || scene || storeResult || unwrap || counted || bindingVisible || (event && !emits) || timer || cancelTimer || !returned.empty());
    properties_->setRowVisible(repeatSceneTimer_, timer != nullptr);
    repeatSceneTimer_->setChecked(timer && timer->repeat);
    properties_->setRowVisible(sceneTarget_, runScenes || goToScene);
    if (runScenes || goToScene) {
        QStringList scenes;
        for (const auto& candidate : symbols_.scenes)
            scenes.push_back(text(candidate.name));
        const auto target = text(runScenes ? runScenes->initial : goToScene->target);
        if (!scenes.contains(target))
            scenes.prepend(target);
        updateChoices(*sceneTarget_, scenes, target);
    }
    properties_->setRowVisible(type_, declaration != nullptr);
    properties_->setRowVisible(constant_, declaration != nullptr);
    constant_->setChecked(declaration && declaration->constant);
    properties_->setRowVisible(casePattern_, arm != nullptr);
    if (arm)
        updateChoices(*casePattern_, matchPatterns(symbols_), text(arm->pattern));
    properties_->setRowVisible(value_, valueVisible);
    valueExpression_->setVisible(valueVisible && !comment);
    rightExpression_->setVisible(!each);
    properties_->setRowVisible(sceneParameterType_, sceneParameter != nullptr);
    properties_->setRowVisible(sceneParameterDefault_, sceneParameter != nullptr);
    if (sceneParameter) {
        sceneParameterType_->setText(QString::fromUtf8(typeName(sceneParameter->type)));
        sceneParameterDefault_->setText(sceneParameter->initializer ? text(*sceneParameter->initializer) : tr("Required"));
    }
    properties_->setRowVisible(definition_, routine || record || enumeration || contract || scene || sceneParameter || test);
    definition_->setText(test ? tr("Rename Test…") :
        scene || sceneParameter ? tr("Edit Entry Parameters…") : tr("Edit Definition"));
    const auto constructible = declaration ? recordForType(symbols_, typeName(declaration->type)) : std::nullopt;
    properties_->setRowVisible(construct_, constructible.has_value());
    if (constructible)
        construct_->setText(tr("Construct %1…").arg(text(constructible->name)));
    properties_->setRowVisible(exported_, block && sheet->document().kind == SheetKind::Module && canExport(*block));
    exported_->setChecked(block && block->exported);
    const bool dataRow = block && dataDefinition(*block, false);
    goToDefinition_->setText(runScenes || goToScene ? tr("Open Target Scene") :
        dataRow ? tr("Open Data Row") : tr("Go to Definition"));
    properties_->setRowVisible(goToDefinition_, runScenes || goToScene || dataRow ||
        (call && (selectedCall() || callSignature != calls_.end())));
    blockBehavior_->setVisible(block && canDisable(*block));
    blockInverted_->setVisible(block && canInvert(*block));
    blockEnabled_->setChecked(block && !block->disabled);
    blockInverted_->setChecked(block && block->inverted);
    blockDetails_->setVisible(block != nullptr);
    blockDescription_->setText(block ? text(block->description) : QString{});
    blockNotes_->setText(block ? text(block->notes) : QString{});
    blockAccent_->setCurrentIndex(std::max(0, blockAccent_->findData(block ? text(block->accent) : QString{})));
    blockBadge_->setCurrentIndex(std::max(0, blockBadge_->findData(block ? text(block->badge) : QString{})));
    inspectorFields_->setVisible(valueVisible || update || collection || section || routine || record || enumeration ||
        contract || call || arm || scene || runScenes || goToScene || sceneParameter || cancelTimer || test);
    inspectorGroupTitle_->setText(call ? tr("Arguments") : comparison ? tr("Expression") : tr("Properties"));
    id_->setVisible(block);
    id_->setText(block ? tr("ID: %1").arg(text(block->id).left(8)) : QString{});
    id_->setToolTip(block ? text(block->id) : QString{});
    inspectorMeta_->setVisible(block || sceneParameter);
    inspectorMeta_->setText(sceneParameter ? tr("Scene entry parameter") : comparison ? tr("Condition") : block && isAction(*block) ? tr("Action")
        : global || record || enumeration || contract ? tr("Declaration") : comment ? tr("Comment block") : tr("Event"));
    inspectorIcon_->setPixmap(icon(sceneParameter ? Icon::Text : comparison ? Icon::Compare : print ? Icon::Print : global ? Icon::Globe :
        comment ? Icon::Comment : record || enumeration || contract || collection ? Icon::Panels : repeat || whileLoop || each || counted ? Icon::Redo :
        routine ? Icon::Function : block ? Icon::Flag : Icon::Settings).pixmap(19, 19));

    const DeclaredType integer = Type::Integer;
    const DeclaredType boolean = Type::Boolean;
    const DeclaredType seconds = Type::F64;
    const DeclaredType* expected = declaration ? &declaration->type :
        counted || repeat ? &integer : whileLoop || condition || elseIf ||
        (assertion && (assertion->kind == AssertionKind::True || assertion->kind == AssertionKind::False)) ? &boolean :
        timer ? &seconds : pop && symbols_.sceneResult ? &*symbols_.sceneResult : nullptr;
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
    const auto compared = comparison ? expressionType(comparison->left, symbols_) :
        expectedValue ? expressionType(assertion->actual, symbols_) : std::nullopt;
    const auto* rightType = collectionIndex ? &indexType : counted ? &integer : compared ? &*compared : nullptr;
    properties_->setRowVisible(expectedType_, expected || caseType || match);
    expectedType_->setText(expected ? tr("Expected type  %1").arg(QString::fromUtf8(typeName(*expected))) :
        caseType ? tr("Binding type  %1").arg(QString::fromUtf8(typeName(*caseType))) :
        match && symbols_.matchType ? tr("Subject type  %1").arg(QString::fromUtf8(typeName(*symbols_.matchType))) :
        tr("Choose a string, number, enum, Optional, or Result."));
    std::vector<CallChoices> suggestedCalls;
    const auto addCall = [&](const Callable& call) {
        CallChoices suggestions{text(call.target), {}, {}, QString::fromUtf8(typeName(call.signature.result))};
        QStringList parameters;
        for (const auto& parameter : call.signature.parameters) {
            auto choices = choicesFor(symbols_, &parameter.type);
            if (typeName(parameter.type) == "string")
                choices.append(assetChoices(call.target, parameter));
            suggestions.arguments.push_back(std::move(choices));
            suggestions.parameterNames.push_back(text(parameter.name));
            const auto label = QStringLiteral("%1: %2").arg(text(parameter.name), QString::fromUtf8(typeName(parameter.type)));
            parameters.push_back(parameter.initializer ? label + tr(" = %1").arg(text(*parameter.initializer)) : label);
        }
        if (!suggestions.arguments.empty())
            for (const auto& choice : call.signature.firstArgumentChoices)
                suggestions.arguments.front().push_back(text(choice));
        suggestions.signature = QStringLiteral("%1(%2) → %3").arg(suggestions.target, parameters.join(", "), suggestions.result);
        suggestedCalls.push_back(std::move(suggestions));
    };
    for (const auto& callable : calls_)
        addCall(callable);
    for (const auto& standard : builtins)
        addCall(builtinCallable(standard));
    const DeclaredType stringType = Type::String;
    suggestedCalls.push_back({"Enum.TryParse", {choicesFor(symbols_, &stringType)},
        tr("Enum.TryParse<EnumType>(name: string) → Optional<EnumType>"), "void"});
    QStringList numericValues{"0"};
    for (const auto& binding : symbols_.variables)
        if (const auto type = builtinType(typeName(binding.type)); type && isNumeric(*type))
            numericValues.push_back(text(binding.name));
    for (const auto target : numericTypes) {
        const auto type = QString::fromUtf8(typeName(target));
        const auto name = QStringLiteral("TryConvert.%1").arg(type);
        const auto result = QStringLiteral("Optional<%1>").arg(type);
        suggestedCalls.push_back({name, {numericValues}, tr("%1(number) → %2").arg(name, result), result});
    }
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
    auto valueChoices = choicesFor(symbols_, expected);
    if (unwrap) {
        valueChoices.clear();
        for (const auto& item : symbols_.variables)
            if (outcomeTypeName(typeName(item.type)))
                valueChoices.push_back(text(item.name));
        for (const auto& call : suggestedCalls)
            if (outcomeTypeName(call.result.toStdString()))
                valueChoices.push_back(call.target + "()");
    }
    if (event) {
        const DeclaredType string = Type::String;
        valueChoices = choicesFor(symbols_, &string);
        for (const auto& enumeration : symbols_.enums) {
            const DeclaredType type = enumeration.name;
            valueChoices.append(choicesFor(symbols_, &type));
        }
    }
    static_cast<ExpressionEdit*>(value_)->setChoices(comment ? QStringList{} : each ? collections : valueChoices,
        comment ? std::vector<CallChoices>{} : suggestedCalls, expected ? QString::fromUtf8(typeName(*expected)) : QString{});
    static_cast<ExpressionEdit*>(right_)->setChoices(each ? QStringList{} : choicesFor(symbols_, rightType),
        each ? std::vector<CallChoices>{} : std::move(suggestedCalls), rightType ? QString::fromUtf8(typeName(*rightType)) : QString{});
    const auto* stepType = near ? (compared ? &*compared : &seconds) : &integer;
    static_cast<ExpressionEdit*>(step_)->setChoices(choicesFor(symbols_, stepType), argumentCompletions_,
        QString::fromUtf8(typeName(*stepType)));
    if (sheet)
        sheet->setInlineChoices(valueChoices, argumentCompletions_);
    QStringList variables;
    if (assignment || update)
        for (const auto& item : symbols_.variables)
            variables.push_back(text(item.name));
    if (storeResult && !declareResult) {
        for (const auto& item : symbols_.variables)
            if (typeName(item.type) == resultType)
                variables.push_back(text(item.name));
    }
    if (event && !emits)
        for (const auto& handler : calls_)
            if (handler.signature.owner.empty() && handler.signature.result == DeclaredType{Type::Void} &&
                handler.signature.parameters.size() <= 1)
                variables.push_back(text(handler.target));
    if (!returned.empty() || cancelTimer) {
        variables.clear();
        const auto requested = cancelTimer ? std::string("SceneTimer") : returned;
        for (const auto& variable : symbols_.variables)
            if (typeName(variable.type) == requested)
                variables.push_back(text(variable.name));
    }
    name_->setPlaceholderText(event && event->operation == EventOperation::Unsubscribe ? tr("All handlers for this key") :
        !returned.empty() ? text(returned) : declareResult ? tr("Name") : storeResult ? tr("Optional") : QString{});
    setCompletion(*name_, collection ? collections : variables);

    auto* label = qobject_cast<QLabel*>(properties_->labelForField(name_));
    label->setText(event ? tr("Handler") : arm ? tr("Binding name") : declareResult || unwrap ? tr("Local variable") :
        storeResult || !returned.empty() ? tr("Store result in") : repeat || counted ? tr("Index") : each ? tr("Item name") : collection ? tr("Collection") :
        (assignment || update) ? tr("Target") : tr("Name"));
    qobject_cast<QLabel*>(properties_->labelForField(right_))->setText(expectedValue ? tr("Expected") : emits ? tr("Payload") : counted ? tr("Through") : each ? tr("Index or key name") :
        collectionIndex ? (indexType == DeclaredType{Type::String} ? tr("Key") : tr("Index")) : tr("Right value"));
    value_->setPlaceholderText(expected && typeName(*expected) == "string" ? tr("<empty>") : QString{});
    right_->setPlaceholderText(each || emits ? tr("Optional") : QString{});
    const QSignalBlocker typeTextSignals(type_->lineEdit());
    if (declaration) {
        kind_->setText(declaration->constant ? (local ? tr("Local Constant") : tr("Global Constant")) :
            local ? tr("Local Variable") : tr("Global Variable"));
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
    } else if (test) {
        kind_->setText(tr("Test %1").arg(text(test->name)));
    } else if (assertion) {
        kind_->setText(text(assertionName(assertion->kind)));
        valueLabel_->setText(tr("Actual"));
        value_->setText(text(assertion->actual));
        right_->setText(text(assertion->expected));
        step_->setText(text(assertion->tolerance));
    } else if (comparison) {
        kind_->setText(tr("Compare Values"));
        valueLabel_->setText(tr("Left value"));
        value_->setText(text(comparison->left));
        operation_->setCurrentIndex(operation_->findData(static_cast<int>(comparison->operation)));
        right_->setText(text(comparison->right));
    } else if (match) {
        kind_->setText(tr("Match"));
        valueLabel_->setText(tr("Subject"));
        value_->setText(text(match->subject));
    } else if (arm) {
        kind_->setText(arm->pattern == "_" ? tr("Otherwise") : tr("Case %1").arg(text(arm->pattern)));
        name_->setText(text(arm->binding));
    } else if (condition || elseIf) {
        kind_->setText(condition ? tr("If") : tr("Else If"));
        valueLabel_->setText(tr("Condition"));
        value_->setText(text(condition ? condition->test : elseIf->test));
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
    } else if (sceneParameter) {
        kind_->setText(text(sceneParameter->name));
    } else if (scene) {
        kind_->setText(tr("Scene"));
        name_->setText(text(scene->name));
    } else if (phase) {
        kind_->setText(tr(scenePhaseName(*phase)));
    } else if (runScenes || goToScene) {
        kind_->setText(runScenes ? tr("Run Scenes") : goToScene->push ? tr("Push Scene") : tr("Go to Scene"));
        if (goToScene)
            name_->setText(text(goToScene->destination));
    } else if (pop) {
        kind_->setText(tr("Pop Scene"));
        valueLabel_->setText(tr("Result"));
        value_->setText(text(pop->value));
        value_->setPlaceholderText(tr("Empty returns no result"));
    } else if (timer) {
        kind_->setText(tr("Start Scene Timer"));
        name_->setText(text(timer->name));
        valueLabel_->setText(tr("Seconds"));
        value_->setText(text(timer->seconds));
    } else if (cancelTimer) {
        kind_->setText(tr("Cancel Scene Timer"));
        name_->setText(text(cancelTimer->name));
    } else if (block && std::holds_alternative<StopScenes>(block->content)) {
        kind_->setText(tr("Stop Scenes"));
    } else if (routine) {
        const auto title = routine->owner.empty() ? tr("Function %1") : routine->role == Routine::Role::Constructor ?
            tr("Constructor %1") : routine->role == Routine::Role::Property ? tr("Property %1") : tr("Method %1");
        kind_->setText(title.arg(text(routine->name)));
    } else if (contract) {
        kind_->setText(tr("Interface %1").arg(text(contract->name)));
    } else if (record) {
        kind_->setText(record->byValue ? tr("Value Struct %1").arg(text(record->name)) : tr("Struct %1").arg(text(record->name)));
    } else if (call) {
        kind_->setText(tr("Call %1").arg(text(call->target)));
        name_->setText(text(call->destination));
    } else if (event) {
        kind_->setText(QCoreApplication::translate("FlowEvent", eventActionName(event->operation)));
        valueLabel_->setText(tr("Event key"));
        value_->setText(text(event->key));
        if (emits)
            right_->setText(text(event->argument));
        else
            name_->setText(text(event->argument));
    } else if (unwrap) {
        kind_->setText(tr("Unwrap or Return"));
        name_->setText(text(unwrap->name));
        valueLabel_->setText(tr("Result or Optional"));
        value_->setText(text(unwrap->value));
        if (const auto inferred = expressionType(unwrap->value, symbols_))
            if (const auto outcome = outcomeTypeName(typeName(*inferred))) {
                properties_->setRowVisible(expectedType_, true);
                expectedType_->setText(outcome->error.empty() ? tr("Local type %1. Returns None if empty.").arg(text(outcome->value)) :
                    tr("Local type %1. Returns error of type %2 on failure.").arg(text(outcome->value), text(outcome->error)));
            }
    } else if (ret) {
        kind_->setText(tr("Return"));
        valueLabel_->setText(tr("Value"));
        value_->setText(text(ret->value));
    } else if (block && std::holds_alternative<LoopControl>(block->content)) {
        kind_->setText(std::get<LoopControl>(block->content) == LoopControl::Break ? tr("Break") : tr("Continue"));
    } else {
        kind_->setText(block ? tr("On Application Start") : tr("Select a source block."));
    }
    updateInvocation(call, runScenes, goToScene);
    const bool flagged = block && liveDiagnostic_ && liveDiagnostic_->location.documentId == sheet->document().id &&
        liveDiagnostic_->location.blockId == block->id;
    liveDiagnosticText_->setVisible(flagged);
    if (flagged)
        liveDiagnosticText_->setText(localizeDiagnostic(text(liveDiagnostic_->message)));
    if (selectionText_)
        selectionText_->setText(block ? kind_->text() : QString{});
    if (newSheetAction_)
        updateActions();
}

void Window::commitProperties()
{
    if (debugging_ || updatingProperties_)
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
        Global variable{name, std::move(type), std::move(value), constant_->isChecked()};
        if (local)
            sheet->editBlock(Local{std::move(variable)});
        else
            sheet->editBlock(std::move(variable));
    } else if (std::holds_alternative<Comment>(block->content))
        sheet->editBlock(Comment{value});
    else if (std::holds_alternative<ConsolePrint>(block->content))
        sheet->editBlock(ConsolePrint{value});
    else if (const auto* assertion = std::get_if<Assertion>(&block->content))
        sheet->editBlock(Assertion{assertion->kind, value, right_->text().toStdString(), step_->text().toStdString()});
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
    else if (std::holds_alternative<Match>(block->content))
        sheet->editBlock(Match{value});
    else if (const auto* arm = std::get_if<MatchArm>(&block->content)) {
        const auto pattern = casePattern_->currentText().trimmed().toStdString();
        const auto binding = pattern != arm->pattern && symbols_.matchType && !casePayload(pattern, *symbols_.matchType) ?
            std::string{} : name;
        sheet->editBlock(MatchArm{pattern, binding});
    } else if (std::holds_alternative<If>(block->content))
        sheet->editBlock(If{value});
    else if (std::holds_alternative<ElseIf>(block->content))
        sheet->editBlock(ElseIf{value});
    else if (std::holds_alternative<While>(block->content))
        sheet->editBlock(While{value});
    else if (std::holds_alternative<Group>(block->content))
        sheet->editBlock(Group{name});
    else if (std::holds_alternative<Scene>(block->content)) {
        if (!renameScene(*sheet, *block, text(name)))
            updateProperties();
    } else if (std::holds_alternative<PopScene>(block->content)) {
        sheet->editBlock(PopScene{value});
    } else if (std::holds_alternative<SceneTimer>(block->content)) {
        sheet->editBlock(SceneTimer{name, value, repeatSceneTimer_->isChecked()});
    } else if (std::holds_alternative<CancelSceneTimer>(block->content)) {
        sheet->editBlock(CancelSceneTimer{name});
    } else if (std::holds_alternative<RunScenes>(block->content) || std::holds_alternative<GoToScene>(block->content)) {
        const auto* run = std::get_if<RunScenes>(&block->content);
        const auto* go = std::get_if<GoToScene>(&block->content);
        const auto target = sceneTarget_->currentText().toStdString();
        std::vector<std::string> arguments;
        if (target == (run ? run->initial : go->target)) {
            for (const auto* editor : argumentEditors_)
                arguments.push_back(editor->currentText().trimmed().toStdString());
            while (!arguments.empty() && arguments.back().empty())
                arguments.pop_back();
        }
        if (run)
            sheet->editBlock(RunScenes{target, std::move(arguments)});
        else
            sheet->editBlock(GoToScene{target, std::move(arguments), go->push, target == go->target && go->push ? name : std::string{}});
    } else if (std::holds_alternative<ForEach>(block->content))
        sheet->editBlock(ForEach{value, name, right_->text().toStdString()});
    else if (const auto* collection = std::get_if<CollectionUpdate>(&block->content))
        sheet->editBlock(CollectionUpdate{collection->operation, name,
            right_->isHidden() ? collection->index : right_->text().toStdString(),
            value_->isHidden() ? collection->value : value});
    else if (const auto* event = std::get_if<EventAction>(&block->content))
        sheet->editBlock(EventAction{event->operation, value, event->operation == EventOperation::Emit ?
            right_->text().toStdString() : name});
    else if (std::holds_alternative<Return>(block->content))
        sheet->editBlock(Return{value});
    else if (std::holds_alternative<Unwrap>(block->content))
        sheet->editBlock(Unwrap{name, value});
    else if (const auto* call = std::get_if<Invoke>(&block->content)) {
        const auto target = callTarget_->currentText().toStdString();
        if (target != call->target) {
            const auto selected = std::ranges::find(calls_, target, &Callable::target);
            const auto* builtin = findBuiltin(target);
            if (!builtin && selected == calls_.end()) {
                auto updated = *call;
                updated.target = target;
                sheet->editBlock(std::move(updated));
            } else {
                const auto callable = builtin ? builtinCallable(*builtin) : *selected;
                auto updated = callBlock(callable);
                if (call->declareResult && callable.signature.result != DeclaredType{Type::Void}) {
                    updated.declareResult = true;
                    updated.destination = call->destination;
                }
                sheet->editBlock(std::move(updated));
            }
        } else {
            Invoke updated{target, {}, name_->isHidden() ? call->destination : name, call->declareResult};
            auto supplied = argumentSourceSlots_;
            for (std::size_t i = 0; i < argumentEditors_.size(); ++i)
                if (std::ranges::find(supplied, i) == supplied.end() && !argumentEditors_[i]->currentText().isEmpty())
                    supplied.push_back(i);
            std::erase_if(supplied, [&](std::size_t i) {
                return argumentParameters_[i].initializer && argumentEditors_[i]->currentText().isEmpty();
            });
            bool positional = true;
            for (std::size_t i = 0; i < supplied.size(); ++i)
                positional &= supplied[i] == i;
            const bool canName = std::ranges::all_of(supplied, [&](std::size_t i) {
                return !argumentParameters_[i].name.empty();
            });
            if (!positional && !canName) {
                updated.arguments = call->arguments;
                updated.argumentNames = call->argumentNames;
            } else {
                const bool named = (!positional || namedCallArguments_->isChecked()) && canName;
                for (const auto i : supplied) {
                    updated.arguments.push_back(argumentEditors_[i]->currentText().toStdString());
                    if (named)
                        updated.argumentNames.push_back(argumentParameters_[i].name);
                }
                namedCallArguments_->setChecked(named);
            }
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

void Window::applyEditorPreferences()
{
    for (int index = 0; index < tabs_->count(); ++index) {
        sheetAt(index)->setEditorPreferences(editorPreferences_);
        sheetAt(index)->setArgumentHints(argumentHints_);
    }
    for (auto* field : findChildren<QLineEdit*>())
        if (auto* editor = dynamic_cast<ExpressionEdit*>(field))
            editor->setEditorPreferences(editorPreferences_);
}

void Window::setInspectorLayout(bool sideBySide)
{
    propertiesDock_->setFloating(false);
    libraryDock_->setFloating(false);
    if (sideBySide) {
        removeDockWidget(libraryDock_);
        addDockWidget(dockWidgetArea(propertiesDock_), libraryDock_);
        splitDockWidget(propertiesDock_, libraryDock_, Qt::Horizontal);
    } else {
        tabifyDockWidget(propertiesDock_, libraryDock_);
    }
    propertiesDock_->show();
    libraryDock_->show();
    if (!sideBySide)
        propertiesDock_->raise();
    updateDockHeaders();
}

void Window::settings()
{
    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("FlowLang Studio Settings"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* body = new QHBoxLayout;
    layout->addLayout(body, 1);
    auto* categories = new QListWidget(&dialog);
    categories->setObjectName("settingsCategories");
    categories->setAccessibleName(tr("Settings categories"));
    categories->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    categories->setFixedWidth(148);
    body->addWidget(categories);
    auto* pages = new QStackedWidget(&dialog);
    pages->setObjectName("settingsPages");
    body->addWidget(pages, 1);
    connect(categories, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex);
    const auto page = [&](const QString& title) {
        categories->addItem(title);
        auto* widget = new QWidget(pages);
        pages->addWidget(widget);
        auto* content = new QVBoxLayout(widget);
        auto* heading = new QLabel(title, widget);
        auto font = heading->font();
        font.setBold(true);
        heading->setFont(font);
        content->addWidget(heading);
        auto* form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        content->addLayout(form);
        content->addStretch(1);
        return form;
    };

    auto* appearance = page(tr("Appearance"));
    auto* language = new QComboBox(&dialog);
    language->setObjectName("studioLanguage");
    language->addItem(tr("System Default"), "system");
    language->addItem(QStringLiteral("English"), "en");
    language->addItem(QStringLiteral("Français"), "fr");
    language->addItem(QStringLiteral("Español"), "es");
    language->addItem(tr("Expanded text (layout testing)"), "expanded");
    const auto selected = QSettings().value("appearance/language", "system").toString();
    language->setCurrentIndex(qMax(0, language->findData(selected)));
    appearance->addRow(tr("Studio language"), language);
    auto* languageHelp = new QLabel(tr("Restart Studio to apply the language. Untranslated controls appear in English."), &dialog);
    languageHelp->setWordWrap(true);
    appearance->addRow(languageHelp);
    connect(language, &QComboBox::currentIndexChanged, &dialog, [language] {
        QSettings().setValue("appearance/language", language->currentData());
    });
    auto* theme = new QComboBox(&dialog);
    theme->setObjectName("themeChoice");
    theme->addItems({tr("Dark"), tr("Light")});
    theme->setCurrentIndex(theme_ == Theme::Dark ? 0 : 1);
    appearance->addRow(tr("Theme"), theme);
    connect(theme, &QComboBox::currentIndexChanged, this, [this](int index) {
        changeTheme(index == 0 ? Theme::Dark : Theme::Light);
    });
    auto* size = new QSpinBox(&dialog);
    size->setObjectName("editorTextSize");
    size->setRange(10, 24);
    size->setSuffix(tr(" px"));
    size->setValue(editorPreferences_.textSize);
    appearance->addRow(tr("Editor text size"), size);
    connect(size, &QSpinBox::valueChanged, this, [this](int pixels) {
        editorPreferences_.textSize = pixels;
        QSettings().setValue("editor/textSize", pixels);
        applyEditorPreferences();
    });

    auto* editor = page(tr("Editor"));
    auto* hints = new QComboBox(&dialog);
    hints->setObjectName("studioArgumentHints");
    hints->addItem(tr("All Calls"), int(ArgumentHints::All));
    hints->addItem(tr("Multiple Arguments"), int(ArgumentHints::Multiple));
    hints->addItem(tr("Off"), int(ArgumentHints::Off));
    hints->setCurrentIndex(hints->findData(int(argumentHints_)));
    editor->addRow(tr("Argument name hints"), hints);
    auto* hintHelp = new QLabel(tr("Show parameter names on call blocks and inside expressions. Explicitly named arguments are always shown."), &dialog);
    hintHelp->setWordWrap(true);
    editor->addRow(hintHelp);
    connect(hints, &QComboBox::currentIndexChanged, this, [this, hints] {
        argumentHints_ = static_cast<ArgumentHints>(hints->currentData().toInt());
        QSettings().setValue("editor/argumentHints", int(argumentHints_));
        applyEditorPreferences();
    });
    auto* display = new QComboBox(&dialog);
    display->setObjectName("expressionDisplay");
    display->addItems({tr("Full"), tr("Compact")});
    display->setCurrentIndex(editorPreferences_.expressionDisplay == ExpressionDisplay::Compact ? 1 : 0);
    editor->addRow(tr("Expression previews"), display);
    auto* explanation = new QLabel(tr("Full wraps long expressions. Compact keeps previews on one line."), &dialog);
    explanation->setWordWrap(true);
    editor->addRow(explanation);
    connect(display, &QComboBox::currentIndexChanged, this, [this](int index) {
        editorPreferences_.expressionDisplay = index == 0 ? ExpressionDisplay::Full : ExpressionDisplay::Compact;
        QSettings().setValue("editor/expressionDisplay", index == 0 ? "full" : "compact");
        applyEditorPreferences();
    });
    auto* signatures = new QCheckBox(tr("Show call signature hints"), &dialog);
    signatures->setObjectName("signatureHints");
    signatures->setChecked(editorPreferences_.signatureHints);
    editor->addRow(signatures);
    connect(signatures, &QCheckBox::toggled, this, [this](bool enabled) {
        editorPreferences_.signatureHints = enabled;
        QSettings().setValue("editor/signatureHints", enabled);
        applyEditorPreferences();
    });

    auto* workspace = page(tr("Workspace"));
    auto* dockLayout = new QComboBox(&dialog);
    dockLayout->setObjectName("inspectorLayout");
    dockLayout->addItems({tr("Tabbed"), tr("Side by side")});
    const auto refreshDockChoice = [this, dockLayout] {
        const QSignalBlocker blocker(dockLayout);
        dockLayout->setCurrentIndex(tabifiedDockWidgets(propertiesDock_).contains(libraryDock_) ? 0 : 1);
    };
    refreshDockChoice();
    workspace->addRow(tr("Properties and Block Library"), dockLayout);
    connect(dockLayout, &QComboBox::currentIndexChanged, this, [this](int index) { setInspectorLayout(index == 1); });
    auto* remember = new QCheckBox(tr("Restore saved panel positions"), &dialog);
    remember->setObjectName("rememberLayout");
    remember->setChecked(rememberLayout_);
    workspace->addRow(remember);
    connect(remember, &QCheckBox::toggled, this, [this](bool enabled) {
        rememberLayout_ = enabled;
        QSettings().setValue("workspace/rememberLayout", enabled);
    });
    auto* reset = new QPushButton(tr("Reset Workspace Layout"), &dialog);
    reset->setObjectName("resetSettingsLayout");
    workspace->addRow(reset);
    connect(reset, &QPushButton::clicked, &dialog, [this, refreshDockChoice] {
        resetLayout();
        refreshDockChoice();
    });

    auto* debug = page(tr("Debugger"));
    auto* pin = new QCheckBox(tr("Pin Watch dock"), &dialog);
    pin->setObjectName("pinWatch");
    pin->setChecked(pinWatchAction_->isChecked());
    debug->addRow(pin);
    connect(pin, &QCheckBox::toggled, pinWatchAction_, &QAction::setChecked);
    auto* follow = new QCheckBox(tr("Navigate to the paused block"), &dialog);
    follow->setObjectName("followPausedBlock");
    follow->setChecked(followDebugger_);
    debug->addRow(follow);
    connect(follow, &QCheckBox::toggled, this, [this](bool enabled) {
        followDebugger_ = enabled;
        QSettings().setValue("debugger/followPausedBlock", enabled);
    });

    auto* blockMenu = page(tr("Block Menu"));
    auto* personalized = new QCheckBox(tr("Show up to 10 most-used blocks"), &dialog);
    personalized->setObjectName("personalizedBlockMenu");
    personalized->setChecked(QSettings().value("blockMenu/personalized", true).toBool());
    blockMenu->addRow(personalized);
    connect(personalized, &QCheckBox::toggled, &dialog, [](bool enabled) {
        QSettings().setValue("blockMenu/personalized", enabled);
    });
    auto* resetUsage = new QPushButton(tr("Clear Block Usage"), &dialog);
    resetUsage->setObjectName("resetBlockUsage");
    blockMenu->addRow(resetUsage);
    connect(resetUsage, &QPushButton::clicked, &dialog, [] {
        QSettings().remove("blockMenu/usage");
    });

    const auto spinSetting = [&](QFormLayout* page, const QString& label, const char* key, const char* object,
                                 int minimum, int maximum, int initial) {
        auto* control = new QSpinBox(&dialog);
        control->setObjectName(object);
        control->setRange(minimum, maximum);
        control->setValue(QSettings().value(key, initial).toInt());
        page->addRow(label, control);
        connect(control, &QSpinBox::valueChanged, &dialog, [key](int value) { QSettings().setValue(key, value); });
        return control;
    };
    const auto checkSetting = [&](QFormLayout* page, const QString& label, const char* key, const char* object, bool initial) {
        auto* control = new QCheckBox(label, &dialog);
        control->setObjectName(object);
        control->setChecked(QSettings().value(key, initial).toBool());
        page->addRow(control);
        connect(control, &QCheckBox::toggled, &dialog, [key](bool value) { QSettings().setValue(key, value); });
    };
    auto* designer = page(tr("UI Designer"));
    spinSetting(designer, tr("Default preview width"), "uiDesigner/width", "defaultUiPreviewWidth", 160, 2560, 640);
    spinSetting(designer, tr("Default preview height"), "uiDesigner/height", "defaultUiPreviewHeight", 120, 2000, 400);
    checkSetting(designer, tr("Show the preview grid by default"), "uiDesigner/grid", "defaultUiPreviewGrid", false);
    checkSetting(designer, tr("Remember the selected skin"), "uiDesigner/rememberSkin", "rememberUiSkin", true);

    auto* testing = page(tr("Testing"));
    auto* timeout = spinSetting(testing, tr("Timeout per test"), "testing/timeoutSeconds", "testTimeoutSeconds", 1, 600, 30);
    timeout->setSuffix(tr(" s"));
    checkSetting(testing, tr("Stop Run All after the first failure"), "testing/stopOnFailure", "stopTestsOnFailure", false);

    auto* run = page(tr("Run and Output"));
    auto* runPanel = new QComboBox(&dialog);
    runPanel->setObjectName("runStartupPanel");
    runPanel->addItem(tr("Keep current panel"), "current");
    runPanel->addItem(tr("Output"), "output");
    runPanel->addItem(tr("Debugger"), "debugger");
    runPanel->addItem(tr("Scene Inspector"), "sceneInspector");
    const auto startupPanel = QSettings().value("run/startupPanel", "current").toString();
    runPanel->setCurrentIndex(qMax(0, runPanel->findData(startupPanel)));
    run->addRow(tr("Panel when starting a run"), runPanel);
    connect(runPanel, &QComboBox::currentIndexChanged, &dialog, [runPanel] {
        QSettings().setValue("run/startupPanel", runPanel->currentData());
    });
    checkSetting(run, tr("Use temporary saves for scene previews"), "run/previewTemporarySaves", "defaultTemporarySaves", true);
    checkSetting(run, tr("Clear output when starting a run"), "output/clearOnRun", "clearOutputOnRun", true);
    auto* lines = spinSetting(run, tr("Output history"), "output/maxLines", "outputHistoryLines", 100, 100000, 20000);
    lines->setSuffix(tr(" lines"));
    connect(lines, &QSpinBox::valueChanged, output_, &QPlainTextEdit::setMaximumBlockCount);

    categories->setCurrentRow(0);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::accept);
    dialog.resize(QSize(670, 365).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
    dialog.exec();
}

void Window::resetLayout()
{
    restoreState(originalLayout_);
    propertiesDock_->show();
    propertiesDock_->raise();
    if (pinWatchAction_->isChecked())
        watchesDock_->show();
    updateDockHeaders();
    sizeDefaultDocks();
}

void Window::newProject()
{
    if (debugging_ || testSources_) {
        showStatus(tr("Stop the active session before switching projects."));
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
    project.bundleAssets = true;
    if (const auto result = storage::write(path, project); !result) {
        QMessageBox::warning(this, tr("Create Project"), result.error());
        return;
    }
    useProject(path, std::move(project));
}

void Window::newGameProject()
{
    if (debugging_ || testSources_) {
        showStatus(tr("Stop the active session before switching projects."));
        return;
    }
    if (!confirmSave())
        return;
    StudioDialog dialog(this);
    dialog.setObjectName("newGameProjectDialog");
    dialog.setWindowTitle(tr("New Game Project"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* name = new QLineEdit(tr("My Game"), &dialog);
    name->setObjectName("newGameName");
    name->selectAll();
    form->addRow(tr("Project name"), name);
    GameWindowSettings settings;
    const auto dimensions = [&](const QString& label, const char* widthId, const char* heightId, int w, int h) {
        auto* pair = new QWidget(&dialog);
        auto* row = new QHBoxLayout(pair);
        row->setContentsMargins(0, 0, 0, 0);
        auto* width = new QSpinBox(pair);
        auto* height = new QSpinBox(pair);
        for (auto* field : {width, height})
            field->setRange(1, 16384);
        width->setObjectName(widthId);
        width->setAccessibleName(label + tr(" width"));
        width->setValue(w);
        height->setObjectName(heightId);
        height->setAccessibleName(label + tr(" height"));
        height->setValue(h);
        row->addWidget(width, 1);
        row->addWidget(new QLabel(QStringLiteral("×"), pair));
        row->addWidget(height, 1);
        form->addRow(label, pair);
        return std::pair{width, height};
    };
    const auto [width, height] = dimensions(tr("Window size"), "newGameWindowWidth", "newGameWindowHeight",
        settings.width, settings.height);
    const auto [viewportWidth, viewportHeight] = dimensions(tr("Viewport size"), "newGameViewportWidth",
        "newGameViewportHeight", settings.viewportWidth, settings.viewportHeight);
    auto* renderer = new QComboBox(&dialog);
    renderer->setObjectName("newGameRenderer");
    for (const auto label : gameRendererLabels)
        renderer->addItem(text(label));
    if (const auto* host = hostPublishTarget(); host && host->platform == Platform::macOS &&
        publishing::rendererIssue(*host, GameRenderer::Vulkan).isEmpty())
        renderer->setCurrentIndex(int(GameRenderer::Vulkan));
    form->addRow(tr("Renderer"), renderer);
    if (const auto* host = hostPublishTarget()) {
        auto* support = new QLabel(rendererSupportText(*host), &dialog);
        support->setObjectName("newGameRendererSupport");
        support->setWordWrap(true);
        form->addRow(support);
    }
    auto* scale = new QComboBox(&dialog);
    scale->setObjectName("newGameScale");
    scale->addItems({tr("None"), tr("Pixel Perfect"), tr("Fit"), tr("Fill"), tr("Stretch")});
    scale->setCurrentIndex(int(settings.scale));
    form->addRow(tr("Scale mode"), scale);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    auto* create = buttons->button(QDialogButtonBox::Save);
    create->setText(tr("Create Game…"));
    connect(name, &QLineEdit::textChanged, create, [create](const QString& value) {
        create->setEnabled(!value.trimmed().isEmpty());
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(520, dialog.sizeHint().height());
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto displayName = name->text().trimmed();
    auto filename = displayName;
    filename.replace(QRegularExpression(QStringLiteral(R"([/\\:*?"<>|])")), QStringLiteral("-"));
    auto chosen = QFileDialog::getSaveFileName(this, tr("Create FlowLang Game Project"),
        QDir::home().filePath(filename + ".project"), tr("FlowLang Projects (*.project)"));
    if (chosen.isEmpty())
        return;
    chosen = withExtension(chosen, ".project");
    const QFileInfo manifest(chosen);
    const QString source = manifest.absoluteDir().filePath(manifest.completeBaseName() + ".flow");
    if (manifest.exists() || manifest.isSymLink() || QFileInfo::exists(source) || QFileInfo(source).isSymLink()) {
        QMessageBox::warning(this, tr("Create Game Project"), tr("The project or its starter sheet already exists."));
        return;
    }

    settings.width = width->value();
    settings.height = height->value();
    settings.viewportWidth = viewportWidth->value();
    settings.viewportHeight = viewportHeight->value();
    settings.renderer = GameRenderer(renderer->currentIndex());
    settings.scale = ViewportScale(scale->currentIndex());
    Project project{storage::newId(), displayName.toStdString(), {QFileInfo(source).fileName().toStdString()}};
    project.bundleAssets = true;
    project.gameWindow = settings;

    const auto block = [](BlockContent content, std::vector<Block> actions = {}) {
        return Block{storage::newId(), std::move(content), std::move(actions)};
    };
    const auto call = [&](std::string name) { return block(Invoke{std::move(name)}); };
    Document starter{storage::newId(), {
        block(ApplicationStart{}, {
            block(Invoke{"GameWindow.Open", {}, "opened", true}),
            block(If{"opened"}, {
                block(Defer{}, {call("GameWindow.Close")}),
                block(While{"GameWindow.Poll() && !GameWindow.KeyPressed(\"Escape\")"}, {
                    block(If{"Draw2D.Begin(287133695)"}, {call("Draw2D.Present")})
                })
            }),
            block(Else{}, {block(ConsolePrint{"GameWindow.Error()"})})
        })
    }};
    if (const auto result = storage::write(source, starter); !result) {
        QMessageBox::warning(this, tr("Create Game Project"), result.error());
        return;
    }
    if (const auto result = storage::write(chosen, project); !result) {
        QFile::remove(source);
        QMessageBox::warning(this, tr("Create Game Project"), result.error());
        return;
    }
    useProject(chosen, std::move(project));
}

void Window::openProject()
{
    if (debugging_ || testSources_) {
        showStatus(tr("Stop the active session before switching projects."));
        return;
    }
    const auto path = QFileDialog::getOpenFileName(this, tr("Open FlowLang Project"),
        projectPath_.isEmpty() ? QDir::homePath() : QFileInfo(projectPath_).absolutePath(),
        tr("FlowLang Projects (*.project)"));
    if (!path.isEmpty())
        openProjectPath(path);
}

void Window::useProject(QString path, Project project)
{
    saveWorkspace(false);
    workspaceLock_.reset();
    workspaceFile_.clear();
    savedWorkspace_.clear();
    pendingRecovery_ = {};
    alertedDiskRevisions_.clear();
    while (tabs_->count()) {
        auto* sheet = sheetAt(tabs_->count() - 1);
        histories_.removeStack(&sheet->history());
        tabs_->removeTab(tabs_->count() - 1);
        delete sheet;
    }
    testResults_.clear();
    navigationHistory_.clear();
    projectPath_ = QFileInfo(path).canonicalFilePath();
    project_ = std::move(project);
    publishedProducts_.clear();
    if (QSettings preferences; !preferences.contains("editor/argumentHints")
        && project_.argumentHints != ArgumentHints::Multiple) {
        argumentHints_ = project_.argumentHints;
        preferences.setValue("editor/argumentHints", int(argumentHints_));
    }
    showEditor();
    rememberProject();
    refreshBuildTargets(QSettings().value(buildTargetPreference()).toString());
    loadDebuggerSettings();
    setWindowTitle(tr("FlowLang Studio — %1").arg(text(project_.name)));
    const auto label = brand_->fontMetrics().elidedText(windowTitle(), Qt::ElideRight, 238);
    brand_->setText(label);
    brand_->setToolTip(windowTitle());
    output_->clear();
    problems_->clear();
    profiler_->clear();
    updateExplorer();
    updateActions();
    showStatus(tr("Opened %1.").arg(text(project_.name)));
    restoreWorkspace();
}

QString Window::sheetPath(const std::string& name) const
{
    return QFileInfo(projectPath_).absoluteDir().filePath(text(name));
}

void Window::newSheet(SheetKind kind)
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    const bool sceneFile = kind == SheetKind::Scene;
    const bool functionFile = kind == SheetKind::Functions;
    const bool testFile = kind == SheetKind::Tests;
    const auto extension = QString::fromUtf8(sheetExtension(kind));
    const auto suggested = kind == SheetKind::Module ? QStringLiteral("MyModule") :
        kind == SheetKind::Types ? QStringLiteral("types") : functionFile ? QStringLiteral("functions") :
        testFile ? QStringLiteral("tests") : QStringLiteral("main");
    auto name = sceneFile ? QInputDialog::getText(this, tr("Add Scene"), tr("Scene name"),
        QLineEdit::Normal, QStringLiteral("NewScene")).trimmed() :
        promptFileName(this, testFile ? tr("New Test Sheet") :
            functionFile ? tr("New Function Sheet") : tr("New Source Sheet"), suggested + extension);
    if (name.isEmpty())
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
    Document document{storage::newId(), {}, kind};
    if (sceneFile) {
        const auto sceneName = QFileInfo(name).completeBaseName().toStdString();
        if (QFileInfo(name).fileName() != name || !validIdentifier(sceneName)) {
            showStatus(tr("Enter a scene name such as Workshop or StorageRoom."));
            return;
        }
        if (projectSceneNames().contains(text(sceneName))) {
            showStatus(tr("This project already has a scene named %1.").arg(text(sceneName)));
            return;
        }
        const auto id = storage::newId();
        document.blocks.push_back({id, Scene{sceneName}, {
            {id + "-enter", ScenePhase::Enter, {}},
            {id + "-update", ScenePhase::Update, {}},
            {id + "-exit", ScenePhase::Exit, {}}
        }});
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
    if (const auto result = storage::write(path, document); !result) {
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
    if (sceneFile)
        if (auto* sheet = openTab(path))
            sheet->selectBlock(document.blocks.front().id);
}

bool Window::addProjectImport(const QString& path)
{
    auto updated = project_;
    const auto relative = QFileInfo(projectPath_).absoluteDir().relativeFilePath(path).toStdString();
    if (std::ranges::find(updated.imports, relative) == updated.imports.end()) {
        updated.imports.push_back(relative);
        const auto sources = projectSources(&updated);
        if (!sources) {
            diagnosticFor("FL106", sources.error());
            return false;
        }
        for (const auto& source : sources->documents)
            if (source.native && std::ranges::find(updated.nativeVersions, source.module, &Project::NativeVersion::module) ==
                updated.nativeVersions.end())
                updated.nativeVersions.push_back({source.module, source.native->libraryVersion, source.native->bindingVersion});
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

void Window::newUiLayout()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    const auto requested = promptFileName(this, tr("New UI Layout"), QStringLiteral("GameMenus.ui"));
    if (requested.isEmpty())
        return;
    const auto name = withExtension(requested, ".ui");
    const QFileInfo filename(name);
    if (filename.fileName() != name || !validIdentifier(filename.completeBaseName().toStdString())) {
        showStatus(tr("Give the UI file a valid module name without a directory."));
        return;
    }
    const auto path = sheetPath(name.toStdString());
    if (QFileInfo(path).exists() || QFileInfo(path).isSymLink()) {
        showStatus(tr("A file already exists at %1.").arg(path));
        return;
    }
    const auto example = ui::example(text(storage::newId()), filename.completeBaseName());
    if (const auto result = ui::write(path, example); !result) {
        diagnosticFor("FL106", result.error());
        return;
    }
    if (addProjectUi(path))
        openUiLayout(path);
    else
        QFile::remove(path);
}

void Window::registerUiLayout()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    const auto path = QFileDialog::getOpenFileName(this, tr("Register UI Layout"), QFileInfo(projectPath_).absolutePath(),
        tr("FlowLang UI Layouts (*.ui)"));
    if (!path.isEmpty() && addProjectUi(path))
        openUiLayout(path);
}

bool Window::addProjectUi(const QString& path)
{
    auto updated = project_;
    const auto folder = QFileInfo(projectPath_).absoluteDir();
    const auto relative = folder.relativeFilePath(path).toStdString();
    if (std::ranges::find(updated.uiFiles, relative) != updated.uiFiles.end())
        return true;
    updated.uiFiles.push_back(relative);
    if (auto result = validate(updated); !result) {
        diagnosticFor("FL106", text(result.error()));
        return false;
    }
    QString copiedModule;
    const auto previous = projectSources();
    if (!previous) {
        diagnosticFor("FL106", previous.error());
        return false;
    }
    if (std::ranges::none_of(previous->documents, [](const Document& doc) { return doc.module == "GameUI"; })) {
        const auto bin = QCoreApplication::applicationDirPath();
        const QStringList candidates{QDir(bin).filePath("../share/flowlang/examples/raylib-workshop/GameUI.module"),
            QDir(bin).filePath("../Resources/share/flowlang/examples/raylib-workshop/GameUI.module"),
            QDir(QString::fromUtf8(FLOWLANG_EXAMPLES_PATH)).filePath("raylib-workshop/GameUI.module")};
        const auto bundled = std::ranges::find_if(candidates, [](const QString& file) { return QFileInfo(file).isFile(); });
        const auto modulePath = folder.filePath("GameUI.module");
        if (QFileInfo::exists(modulePath)) {
            const auto module = storage::readDocument(modulePath);
            if (!module || module->module != "GameUI") {
                diagnosticFor("FL106", tr("GameUI.module is already used by another file."));
                return false;
            }
        } else {
            if (bundled == candidates.end() || !QFile::copy(*bundled, modulePath)) {
                diagnosticFor("FL106", tr("Could not copy the optional GameUI module into this project."));
                return false;
            }
            copiedModule = modulePath;
        }
        updated.imports.push_back("GameUI.module");
    }
    const auto sources = projectSources(&updated);
    const auto saved = sources ? storage::write(projectPath_, updated) : std::expected<void, QString>(std::unexpected(sources.error()));
    if (!saved) {
        if (!copiedModule.isEmpty())
            QFile::remove(copiedModule);
        diagnosticFor("FL106", saved.error());
        return false;
    }
    project_ = std::move(updated);
    updateExplorer();
    updateProperties();
    return true;
}

void Window::openUiLayout(const QString& path, const QString& selectedTemplate)
{
    if (debugging_)
        return;
    auto file = ui::read(path);
    if (!file) {
        diagnosticFor("FL106", file.error());
        return;
    }
    std::vector<data::File> skins;
    for (const auto& entry : project_.dataFiles)
        if (auto source = data::read(sheetPath(entry)); source)
            skins.push_back(std::move(*source));
    if (editUiLayout(this, path, QFileInfo(projectPath_).absolutePath(), std::move(*file), skins, selectedTemplate)) {
        updateProperties();
        scheduleDiagnostics();
        showStatus(tr("Saved %1.").arg(QFileInfo(path).fileName()));
    }
}

void Window::newData()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    auto name = promptFileName(this, tr("New Data File"), QStringLiteral("GameData.data"));
    if (name.isEmpty())
        return;
    name = withExtension(name, ".data");
    const auto module = QFileInfo(name).completeBaseName();
    if (QFileInfo(name).fileName() != name || !validIdentifier(module.toStdString())) {
        showStatus(tr("Enter a file name with a valid module name and no folder."));
        return;
    }
    const QFileInfo project(projectPath_);
    const auto path = project.absoluteDir().filePath(name);
    if (const QFileInfo existing(path); existing.exists() || existing.isSymLink()) {
        showStatus(tr("A file already exists at %1.").arg(path));
        return;
    }
    if (editDataFile(this, path, project.absolutePath(), newDataFile(module), registeredAssets(), projectSceneNames(), true))
        addProjectData(path);
}

void Window::registerData()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    const auto path = QFileDialog::getOpenFileName(this, tr("Register Data File"), QFileInfo(projectPath_).absolutePath(),
        tr("FlowLang Data (*.data)"));
    if (!path.isEmpty() && addProjectData(path))
        openData(path);
}

bool Window::addProjectData(const QString& path)
{
    auto updated = project_;
    const auto relative = QFileInfo(projectPath_).absoluteDir().relativeFilePath(path).toStdString();
    if (std::ranges::find(updated.dataFiles, relative) != updated.dataFiles.end())
        return true;
    updated.dataFiles.push_back(relative);
    if (const auto valid = validate(updated); !valid) {
        diagnosticFor("FL106", text(valid.error()));
        return false;
    }
    if (const auto sources = projectSources(&updated); !sources) {
        diagnosticFor("FL106", sources.error());
        return false;
    }
    if (const auto saved = storage::write(projectPath_, updated); !saved) {
        diagnosticFor("FL106", saved.error());
        return false;
    }
    project_ = std::move(updated);
    updateExplorer();
    updateProperties();
    scheduleDiagnostics();
    return true;
}

QStringList Window::projectSceneNames() const
{
    QStringList names;
    for (const auto& entry : project_.sheets) {
        const auto path = sheetPath(entry);
        const auto* tab = openTab(path);
        const auto document = tab ? std::expected<Document, QString>(tab->document()) : storage::readDocument(path);
        if (document)
            for (const auto& [id, name] : sceneOutline(*document))
                names.append(text(name));
    }
    names.removeDuplicates();
    return names;
}

void Window::openData(const QString& path, const QString& table, int row)
{
    if (debugging_)
        return;
    auto file = data::read(path);
    if (!file) {
        diagnosticFor("FL106", file.error());
        return;
    }
    if (editDataFile(this, path, QFileInfo(projectPath_).absolutePath(), std::move(*file), registeredAssets(),
        projectSceneNames(), false, table, row)) {
        updateProperties();
        scheduleDiagnostics();
        showStatus(tr("Saved %1.").arg(QFileInfo(path).fileName()));
    }
}

void Window::registerAsset()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    const auto folder = QFileInfo(projectPath_).absoluteDir();
    auto* selected = explorer_->currentItem();
    if (selected && selected->data(0, Qt::UserRole + 1).toBool())
        selected = selected->parent();
    const auto target = selected && selected->data(0, Qt::UserRole + 6) == "assets"
        ? selected->data(0, Qt::UserRole + 7).toString() : QString{};
    const auto path = QFileDialog::getOpenFileName(this, tr("Register Project Asset"), folder.absolutePath());
    if (!path.isEmpty())
        addRegisteredAsset(path, target.isEmpty() ? QStringLiteral("assets") : target);
}

void Window::openPixelArt(const QString& source)
{
    if (projectPath_.isEmpty() || debugging_ || publishingBatch_)
        return;
    const auto folder = QFileInfo(projectPath_).absoluteDir();
    editPixelArt(*this, source, folder.absolutePath(), [this, folder](const QString& path) {
        const auto relative = folder.relativeFilePath(QFileInfo(path).canonicalFilePath());
        if (!relative.isEmpty() && relative != ".." && !relative.startsWith("../") && QDir::isRelativePath(relative))
            addRegisteredAsset(path);
    });
}

void Window::addRegisteredAsset(const QString& path, const QString& assetFolder)
{
    const auto root = QFileInfo(projectPath_).absoluteDir();
    const QFileInfo input(path);
    if (!input.isFile())
        return;
    const auto source = input.canonicalFilePath();
    const auto inside = root.relativeFilePath(source);
    const auto relative = assetFolder.isEmpty() || inside.startsWith("assets/")
        ? inside : assetFolder + '/' + input.fileName();
    const auto destination = root.filePath(relative);
    if (inside == relative && std::ranges::find(project_.assets, relative.toStdString()) != project_.assets.end())
        return;

    auto updated = project_;
    const bool copy = inside != relative;
    if (std::ranges::any_of(updated.assets, [&](const auto& entry) {
            return text(entry).compare(relative, Qt::CaseInsensitive) == 0;
        })) {
        showStatus(tr("An asset named %1 is already registered.").arg(relative));
        return;
    }
    updated.assets.push_back(relative.toStdString());
    if (const auto valid = validate(updated); !valid) {
        diagnosticFor("FL107", text(valid.error()));
        return;
    }
    if (copy) {
        const QFileInfo output(destination);
        const auto directory = output.absoluteDir();
        if (!root.mkpath(assetFolder) || directory.canonicalPath() != directory.absolutePath() ||
            output.exists() || output.isSymLink() || !QFile::copy(source, destination)) {
            diagnosticFor("FL107", tr("Could not import the asset into %1.").arg(relative));
            return;
        }
    }
    if (const auto result = storage::write(projectPath_, updated); !result) {
        if (copy)
            QFile::remove(destination);
        diagnosticFor("FL107", result.error());
        return;
    }
    project_ = std::move(updated);
    updateExplorer();
}

QStringList Window::registeredAssets() const
{
    QStringList result;
    for (const auto& asset : project_.assets)
        result.push_back(text(asset));
    return result;
}

QStringList Window::assetChoices(std::string_view target, const Parameter& parameter) const
{
    const bool direct = target == "Path.Asset" || target == "Path.AssetOnDisk";
    if (!direct && parameter.assetKind == AssetKind::Any && parameter.name != "path" &&
        parameter.name != "fileName" && parameter.name != "filename")
        return {};
    QStringList result;
    for (const auto& asset : registeredAssets()) {
        if (parameter.assetKind != AssetKind::Any && parameter.assetKind != assetKindFor(asset))
            continue;
        auto literal = QJsonDocument(QJsonArray{asset}).toJson(QJsonDocument::Compact);
        const auto quoted = QString::fromUtf8(literal.sliced(1, literal.size() - 2));
        result.push_back(direct ? quoted : QStringLiteral("Path.Asset(%1)").arg(quoted));
    }
    return result;
}

void Window::previewAsset(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        showStatus(tr("Could not open %1. %2").arg(QFileInfo(path).fileName(), file.errorString()));
        return;
    }
    StudioDialog dialog(this);
    dialog.setWindowTitle(QFileInfo(path).fileName());
    dialog.resize(760, 480);
    auto* layout = new QVBoxLayout(&dialog);
    const auto mime = QMimeDatabase().mimeTypeForFile(QFileInfo(path));
    QImageReader image(path);
    image.setAutoTransform(true);
    const bool readableImage = image.canRead();
    if (readableImage || mime.name().startsWith("image/")) {
        const QPixmap pixels = QPixmap::fromImage(image.read());
        auto* description = new QLabel(pixels.isNull() ? tr("Could not display this image. %1").arg(image.errorString()) :
            tr("%1 × %2 pixels").arg(pixels.width()).arg(pixels.height()), &dialog);
        layout->addWidget(description);
        if (!pixels.isNull()) {
            auto* scroll = new QScrollArea(&dialog);
            scroll->setAlignment(Qt::AlignCenter);
            auto* display = new QLabel;
            display->setObjectName("assetImage");
            scroll->setWidget(display);
            layout->addWidget(scroll, 1);
            auto* zoom = new QComboBox(&dialog);
            zoom->setAccessibleName(tr("Image zoom"));
            for (int percent : {25, 50, 100, 200, 400, 800})
                zoom->addItem(tr("%1%").arg(percent), percent);
            const auto showImage = [display, zoom, pixels] {
                const double scale = std::min({zoom->currentData().toInt() / 100.0,
                    8192.0 / pixels.width(), 8192.0 / pixels.height()});
                const auto scaled = pixels.scaled((pixels.size() * scale).expandedTo({1, 1}),
                    Qt::KeepAspectRatio, scale > 1.0 ? Qt::FastTransformation : Qt::SmoothTransformation);
                display->setPixmap(scaled);
                display->resize(scaled.size());
            };
            zoom->setCurrentIndex(pixels.width() < 160 && pixels.height() < 100 ? 5 :
                pixels.width() > 900 || pixels.height() > 650 ? 1 : 2);
            connect(zoom, &QComboBox::currentIndexChanged, &dialog, showImage);
            showImage();
            layout->addWidget(zoom, 0, Qt::AlignLeft);
        }
    } else if (mime.name().startsWith("audio/") || mime.inherits("application/ogg")) {
        auto* info = new QLabel(tr("%1 · %2").arg(mime.comment(), locale().formattedDataSize(file.size())), &dialog);
        info->setWordWrap(true);
        layout->addWidget(info);
        auto* status = new QLabel(&dialog);
        status->setObjectName("audioPreviewStatus");
        status->setWordWrap(true);
        layout->addWidget(status);
        auto* controls = new QHBoxLayout;
        auto* play = new QPushButton(tr("Play"), &dialog);
        play->setObjectName("audioPreviewPlay");
        auto* stop = new QPushButton(tr("Stop"), &dialog);
        auto* external = new QPushButton(tr("Open in Audio Player"), &dialog);
        controls->addWidget(play);
        controls->addWidget(stop);
        controls->addWidget(external);
        controls->addStretch();
        layout->addLayout(controls);
        layout->addStretch();
        dialog.resize(520, 200);
        const auto openPlayer = [path, status] {
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
                status->setText(QObject::tr("Could not open the system audio player."));
        };
        connect(external, &QPushButton::clicked, &dialog, openPlayer);
        auto* player = new QProcess(&dialog);
        auto executable = QStandardPaths::findExecutable("ffplay");
        QStringList arguments{"-nodisp", "-autoexit", "-loglevel", "error", "-i", path};
#if defined(Q_OS_MACOS)
        if (executable.isEmpty()) {
            executable = QStandardPaths::findExecutable("afplay");
            arguments = {path};
        }
#endif
        stop->setEnabled(false);
        connect(play, &QPushButton::clicked, &dialog, [=] {
            if (executable.isEmpty()) {
                openPlayer();
                return;
            }
            play->setEnabled(false);
            stop->setEnabled(true);
            status->setText(tr("Playing"));
            player->start(executable, arguments);
        });
        connect(stop, &QPushButton::clicked, player, &QProcess::kill);
        connect(player, &QProcess::finished, &dialog, [=](int code, QProcess::ExitStatus exit) {
            play->setEnabled(true);
            stop->setEnabled(false);
            status->setText(exit == QProcess::NormalExit && code != 0 ?
                tr("Playback failed. %1").arg(QString::fromUtf8(player->readAllStandardError()).trimmed()) : QString{});
        });
        connect(player, &QProcess::errorOccurred, &dialog, [=](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                status->setText(player->errorString());
                play->setEnabled(true);
                stop->setEnabled(false);
            }
        });
        connect(&dialog, &QDialog::finished, player, [player] {
            if (player->state() != QProcess::NotRunning) {
                player->kill();
                player->waitForFinished(1000);
            }
        });
    } else {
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
    }
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    if (readableImage && !debugging_) {
        auto* edit = close->addButton(tr("Edit Pixel Art…"), QDialogButtonBox::ActionRole);
        edit->setIcon(icon(Icon::Pencil));
        edit->setObjectName("editAssetPixels");
        connect(edit, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
    }
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::accept);
    layout->addWidget(close);
    if (dialog.exec() == 2) {
        file.close();
        image.setDevice(nullptr);
        openPixelArt(path);
    }
}

void Window::manageDependencies()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("Project Dependencies"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* dependencies = new QTreeWidget(&dialog);
    dependencies->setObjectName("nativeDependencies");
    dependencies->setHeaderLabels({tr("Library / target"), tr("Version"), tr("Run in Studio"), tr("Publish")});
    dependencies->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(dependencies, 1);
    auto* status = new QLabel(&dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* add = actions->addButton(tr("Add Raylib"), QDialogButtonBox::ActionRole);
    auto* setup = actions->addButton(tr("Build Raylib Adapter…"), QDialogButtonBox::ActionRole);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto bin = QCoreApplication::applicationDirPath();
    const QStringList candidates{QDir(bin).filePath("../share/flowlang/examples/raylib-workshop"),
        QDir(bin).filePath("../Resources/share/flowlang/examples/raylib-workshop"),
        QDir(QString::fromUtf8(FLOWLANG_EXAMPLES_PATH)).filePath("raylib-workshop")};
    const auto source = std::ranges::find_if(candidates, [](const QString& folder) {
        return QFileInfo(QDir(folder).filePath("Raylib.module")).isFile();
    });
    const auto templateBinding = source == candidates.end() ? std::expected<Document, QString>(std::unexpected(tr("The Raylib binding template is missing."))) :
        storage::readDocument(QDir(*source).filePath("Raylib.module"));
    const auto managedDirectory = QFileInfo(projectPath_).absoluteDir().filePath("dependencies/Raylib");
    const std::string managedImport = "dependencies/Raylib/Raylib.module";
    QString raylibDirectory;
    bool canUpgrade = false;
    const auto refresh = [&] {
        raylibDirectory.clear();
        canUpgrade = false;
        dependencies->clear();
        const auto sources = projectSources();
        if (!sources) {
            status->setText(sources.error());
            add->setEnabled(false);
            setup->setEnabled(false);
            return;
        }
        for (std::size_t index = 0; index < sources->documents.size(); ++index) {
            const auto& document = sources->documents[index];
            if (!document.native)
                continue;
            if (document.module == "Raylib") {
                raylibDirectory = QFileInfo(sources->paths[qsizetype(index)]).absolutePath();
                bool versionNumber = false;
                const auto installed = text(document.native->bindingVersion).toInt(&versionNumber);
                canUpgrade = templateBinding && templateBinding->native && versionNumber &&
                    document.native->libraryVersion == templateBinding->native->libraryVersion &&
                    installed < text(templateBinding->native->bindingVersion).toInt() &&
                    !QFileInfo(managedDirectory).isSymLink() && raylibDirectory == managedDirectory &&
                    std::ranges::find(project_.imports, managedImport) != project_.imports.end();
            }
            const auto& native = *document.native;
            auto* root = new QTreeWidgetItem(dependencies, {text(document.module),
                tr("%1 · binding %2").arg(text(native.libraryVersion), text(native.bindingVersion))});
            root->setIcon(0, icon(Icon::Panels));
            for (const auto& target : publishTargets()) {
                const auto artifact = std::ranges::find(native.artifacts, target.id, &NativeArtifact::target);
                const bool canRun = artifact != native.artifacts.end() && QFileInfo(text(artifact->library)).isFile();
                const bool canLink = artifact != native.artifacts.end() && !artifact->archives.empty() &&
                    std::ranges::all_of(artifact->archives, [](const std::string& path) { return QFileInfo(text(path)).isFile(); });
                auto* row = new QTreeWidgetItem(root, {QString::fromUtf8(target.label), {},
                    canRun ? tr("Ready") : artifact == native.artifacts.end() ? tr("Unavailable") : tr("Missing files"),
                    canLink ? tr("Ready") : artifact == native.artifacts.end() ? tr("Unavailable") : tr("Missing files")});
                if (artifact != native.artifacts.end())
                    row->setToolTip(2, text(artifact->library));
            }
            root->setExpanded(true);
        }
        add->setText(canUpgrade ? tr("Update Raylib Binding…") : tr("Add Raylib"));
        add->setEnabled(templateBinding && templateBinding->native && (raylibDirectory.isEmpty() || canUpgrade));
        setup->setEnabled(!raylibDirectory.isEmpty() && QFileInfo(QDir(raylibDirectory).filePath("native/CMakeLists.txt")).isFile());
    };
    const auto addBinding = [&] {
        if (!templateBinding || !templateBinding->native)
            return;
        const auto moduleFile = QStringLiteral("Raylib.module");
        const QDir input(*source);
        const QDir project(QFileInfo(projectPath_).absolutePath());
        const auto destination = managedDirectory;
        const auto path = QDir(destination).filePath(moduleFile);
        const bool upgrading = canUpgrade;
        auto* opened = upgrading ? openTab(path) : nullptr;
        if (opened && !opened->history().isClean()) {
            status->setText(tr("Save or close the Raylib module before updating."));
            return;
        }
        if ((!upgrading && (QFileInfo::exists(destination) || QFileInfo(destination).isSymLink())) ||
            !project.mkpath("dependencies")) {
            status->setText(tr("Could not create %1.").arg(destination));
            return;
        }
        if (upgrading && QMessageBox::question(&dialog, tr("Update Raylib Binding"),
                tr("Update Raylib to binding %1? A backup of the current binding will be kept next to it.")
                    .arg(text(templateBinding->native->bindingVersion))) != QMessageBox::Yes)
            return;
        QTemporaryDir staged(project.filePath("dependencies/.binding-XXXXXX"));
        if (!staged.isValid()) {
            status->setText(staged.errorString());
            return;
        }
        if (!QFile::copy(input.filePath(moduleFile), staged.filePath(moduleFile))) {
            status->setText(tr("Could not copy %1.").arg(moduleFile));
            return;
        }
        QDirIterator files(input.filePath("native"), QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            const auto path = files.next();
            const auto relative = input.relativeFilePath(path);
            const auto output = staged.filePath(relative);
            if (!QDir().mkpath(QFileInfo(output).absolutePath()) || !QFile::copy(path, output)) {
                status->setText(tr("Could not copy %1.").arg(relative));
                return;
            }
        }
        const auto stagedPath = staged.path();
        const auto backup = upgrading ? project.filePath("dependencies/Raylib-backup-" + text(storage::newId())) : QString{};
        if (upgrading && !QDir().rename(destination, backup)) {
            status->setText(tr("Could not back up %1.").arg(destination));
            return;
        }
        if (!QDir().rename(stagedPath, destination)) {
            const bool restored = !upgrading || QDir().rename(backup, destination);
            status->setText(restored ? tr("Could not install %1.").arg(moduleFile) :
                tr("Could not install %1. The previous copy is at %2.").arg(moduleFile, backup));
            return;
        }
        if (upgrading) {
            auto updated = project_;
            const auto& native = *templateBinding->native;
            const auto pin = std::ranges::find(updated.nativeVersions, "Raylib", &Project::NativeVersion::module);
            if (pin == updated.nativeVersions.end())
                updated.nativeVersions.push_back({"Raylib", native.libraryVersion, native.bindingVersion});
            else
                *pin = {"Raylib", native.libraryVersion, native.bindingVersion};
            const auto verified = storage::loadSources(projectPath_, updated);
            const auto saved = verified ? storage::write(projectPath_, updated) :
                std::expected<void, QString>(std::unexpected(verified.error()));
            if (!saved) {
                const bool restored = QDir().rename(destination, stagedPath) && QDir().rename(backup, destination);
                status->setText(restored ? saved.error() : tr("%1 The previous copy is at %2.").arg(saved.error(), backup));
                return;
            }
            project_ = std::move(updated);
            if (opened)
                opened->loadRefactoredDocument(*templateBinding);
            updateExplorer();
            updateProperties();
            status->setText(tr("Raylib updated. The previous copy is at %1.").arg(backup));
        } else if (addProjectImport(path)) {
            status->setText(tr("Raylib is pinned to this project."));
        } else if (QDir().rename(destination, stagedPath)) {
            status->setText(tr("Raylib could not be added. See Problems for the import error."));
        } else {
            status->setText(tr("Files were copied to %1. See Problems for the import error.").arg(destination));
        }
        refresh();
    };
    connect(add, &QPushButton::clicked, &dialog, addBinding);
    connect(setup, &QPushButton::clicked, &dialog, [&] {
        const auto sdk = QFileDialog::getExistingDirectory(&dialog, tr("Select the extracted Raylib 6.2 SDK"));
        if (sdk.isEmpty())
            return;
        const auto cmake = QStandardPaths::findExecutable("cmake");
        if (cmake.isEmpty()) {
            status->setText(tr("CMake could not be found on PATH."));
            return;
        }
        const QDir library(raylibDirectory);
        const auto build = library.filePath("native-build");
        auto config = QStringList{"-S", library.filePath("native"), "-B", build, "-DCMAKE_BUILD_TYPE=Release",
            "-DFLOWLANG_RAYLIB_SDK=" + sdk};
#ifdef Q_OS_MACOS
        if (const auto* host = hostPublishTarget())
            config << (host->architecture == Architecture::Arm64 ? "-DCMAKE_OSX_ARCHITECTURES=arm64" : "-DCMAKE_OSX_ARCHITECTURES=x86_64");
#endif
        const auto run = [&](const QStringList& arguments) {
            QProcess process;
            process.setProcessChannelMode(QProcess::MergedChannels);
            process.start(cmake, arguments);
            if (!process.waitForStarted(3000))
                return process.errorString();
            if (!process.waitForFinished(45000))
                return tr("The Raylib adapter build did not finish.");
            return process.exitCode() == 0 ? QString{} : QString::fromUtf8(process.readAll()).trimmed();
        };
        auto error = run(config);
        if (error.isEmpty())
            error = run({"--build", build, "--config", "Release"});
        status->setText(error.isEmpty() ? tr("Raylib adapter built.") : error);
        refresh();
    });
    refresh();
    dialog.resize(QSize(770, 465).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
    dialog.exec();
}

void Window::importNativeHeader()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("Import C Header"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    const auto folder = QFileInfo(projectPath_).absolutePath();
    const auto fileField = [&](const QString& label, const QString& filter) {
        auto* row = new QWidget(&dialog);
        auto* fieldLayout = new QHBoxLayout(row);
        fieldLayout->setContentsMargins(0, 0, 0, 0);
        auto* field = new QLineEdit(row);
        auto* browse = new QPushButton(tr("Browse…"), row);
        fieldLayout->addWidget(field, 1);
        fieldLayout->addWidget(browse);
        form->addRow(label, row);
        connect(browse, &QPushButton::clicked, &dialog, [&, field, label, filter] {
            const auto selected = QFileDialog::getOpenFileName(&dialog, label, folder, filter);
            if (!selected.isEmpty())
                field->setText(selected);
        });
        return field;
    };
    auto* header = fileField(tr("C header"), tr("C Headers (*.h);;All Files (*)"));
    auto* archive = fileField(tr("Static library"), tr("Static Libraries (*.a *.lib);;All Files (*)"));
    auto* name = new QLineEdit(&dialog);
    auto* version = new QLineEdit("1.0", &dialog);
    auto* includes = new QLineEdit(&dialog);
    includes->setPlaceholderText(tr("Optional include directories separated by ;"));
    auto* defines = new QLineEdit(&dialog);
    defines->setPlaceholderText(tr("Optional NAME=VALUE definitions separated by ;"));
    auto* link = new QLineEdit(&dialog);
    link->setPlaceholderText(tr("Optional platform link options"));
    form->addRow(tr("Module name"), name);
    form->addRow(tr("Library version"), version);
    form->addRow(tr("Include directories"), includes);
    form->addRow(tr("Definitions"), defines);
    form->addRow(tr("Linker arguments"), link);
    auto* declarations = new QTreeWidget(&dialog);
    declarations->setObjectName("cHeaderDeclarations");
    declarations->setHeaderLabels({tr("Declaration"), tr("C signature")});
    declarations->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    layout->addWidget(declarations, 1);
    auto* status = new QLabel(&dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* preview = actions->addButton(tr("Scan Header"), QDialogButtonBox::ActionRole);
    auto* build = actions->addButton(tr("Build and Import"), QDialogButtonBox::AcceptRole);
    build->setEnabled(false);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    std::optional<bindings::Header> scanned;
    const auto invalidate = [&] {
        scanned.reset();
        declarations->clear();
        build->setEnabled(false);
    };
    for (auto* field : {header, includes, defines})
        connect(field, &QLineEdit::textChanged, &dialog, invalidate);
    connect(preview, &QPushButton::clicked, &dialog, [&] {
        invalidate();
        QStringList arguments;
        for (const auto& directory : includes->text().split(';', Qt::SkipEmptyParts))
            arguments.push_back("-I" + directory.trimmed());
        for (const auto& define : defines->text().split(';', Qt::SkipEmptyParts))
            arguments.push_back("-D" + define.trimmed());
        const auto result = bindings::scan(header->text(), arguments);
        if (!result) {
            status->setText(result.error());
            return;
        }
        scanned = *result;
        if (name->text().isEmpty())
            name->setText(QFileInfo(header->text()).completeBaseName());
        auto* types = new QTreeWidgetItem(declarations, {tr("Types")});
        for (const auto& type : scanned->types)
            new QTreeWidgetItem(types, {type.name, type.cName});
        auto* functions = new QTreeWidgetItem(declarations, {tr("Functions")});
        for (std::size_t i = 0; i < scanned->functions.size(); ++i) {
            const auto& function = scanned->functions[i];
            auto* item = new QTreeWidgetItem(functions, {function.name, function.signature});
            if (function.supported) {
                item->setData(0, Qt::UserRole, QVariant::fromValue(qulonglong(i)));
                item->setCheckState(0, Qt::Unchecked);
            } else {
                item->setDisabled(true);
                item->setToolTip(0, tr("The importer cannot map this C signature."));
            }
        }
        types->setExpanded(true);
        functions->setExpanded(true);
        build->setEnabled(std::ranges::any_of(scanned->functions, &bindings::FunctionEntry::supported));
        status->setText(tr("Select the functions to import. The binding includes the types they use."));
    });
    connect(build, &QPushButton::clicked, &dialog, [&] {
        if (!scanned || !declarations->topLevelItem(1))
            return;
        std::vector<std::size_t> selected;
        const auto* functions = declarations->topLevelItem(1);
        for (int i = 0; i < functions->childCount(); ++i) {
            const auto* item = functions->child(i);
            if (item->checkState(0) == Qt::Checked)
                selected.push_back(item->data(0, Qt::UserRole).toULongLong());
        }
        const auto imported = bindings::build(*scanned, name->text().trimmed(), version->text().trimmed(),
            archive->text(), folder, selected, QProcess::splitCommand(link->text()));
        if (!imported) {
            status->setText(imported.error());
            return;
        }
        if (addProjectImport(*imported))
            dialog.accept();
        else
            status->setText(tr("The binding was built at %1. See Problems for the import error.").arg(*imported));
    });
    dialog.resize(QSize(820, 650).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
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

void Window::refactorSelection(Sheet& sheet, const QString& block, const QString& field, bool rename, bool binding)
{
    if (debugging_)
        return;
    const auto* declaration = findBlock(sheet.document(), block.toStdString());
    if (!declaration)
        return;
    const auto* routine = std::get_if<Routine>(&declaration->content);
    auto oldName = routine && field.isEmpty() ? text(routine->name) : field;
    if (binding && field.isEmpty()) {
        if (const auto* local = std::get_if<Local>(&declaration->content))
            oldName = text(local->declaration.name);
        else if (const auto* unwrap = std::get_if<Unwrap>(&declaration->content))
            oldName = text(unwrap->name);
        else if (const auto* call = std::get_if<Invoke>(&declaration->content))
            oldName = text(call->destination);
    }
    const SymbolQuery query{{sheet.document().id, declaration->id},
        field.isEmpty() ? std::nullopt : std::optional(field.toStdString()), binding};
    const auto test = containingTest(sheet.document(), declaration->id);

    StudioDialog dialog(this);
    dialog.setWindowTitle(rename ? tr("Rename %1").arg(oldName) : tr("References to %1").arg(oldName));
    dialog.resize(680, 340);
    auto* layout = new QVBoxLayout(&dialog);
    auto* name = new QLineEdit(oldName, &dialog);
    name->setVisible(rename);
    if (rename) {
        auto* form = new QFormLayout;
        form->addRow(tr("New name"), name);
        layout->addLayout(form);
        name->selectAll();
    }
    auto* list = new QTreeWidget(&dialog);
    list->setObjectName("symbolReferenceList");
    list->setHeaderLabels({tr("Sheet"), tr("Expression")});
    list->setRootIsDecorated(false);
    list->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    layout->addWidget(list);
    auto* status = new QLabel(&dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    if (rename) {
        auto* note = new QLabel(tr("Rename and Save writes the affected sheets and resets their Undo history."), &dialog);
        note->setWordWrap(true);
        layout->addWidget(note);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* include = buttons->addButton(tr("Include Another Project…"), QDialogButtonBox::ActionRole);
    include->setVisible(!binding);
    auto* save = rename ? buttons->addButton(tr("Rename and Save"), QDialogButtonBox::AcceptRole) : nullptr;
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    name->setObjectName("symbolName");
    include->setObjectName("includeRefactorProject");
    if (save)
        save->setObjectName("applySymbolRename");
    QStringList projects{projectPath_};
    struct FileChange {
        QByteArray original;
        Document updated;
    };
    const auto scan = [&](bool apply) -> bool {
        list->clear();
        std::map<QString, FileChange> changes;
        std::set<std::tuple<QString, std::string, std::string>> displayed;
        for (const auto& path : projects) {
            const auto sources = [&]() -> std::expected<storage::Sources, QString> {
                if (path == projectPath_)
                    return projectSources(nullptr, {}, nullptr, test.has_value());
                const auto companion = storage::readProject(path);
                if (!companion)
                    return std::unexpected(companion.error());
                return storage::loadSources(path, *companion, [this](const QString& source) -> std::expected<Document, QString> {
                    if (const auto* tab = openTab(source))
                        return tab->document();
                    return storage::readDocument(source);
                });
            }();
            if (!sources) {
                status->setText(sources.error());
                return false;
            }
            auto draft = sources->documents;
            const auto found = refactorSymbol(draft, query, apply ? name->text().toStdString() : std::string{},
                test ? &*test : nullptr);
            if (!found) {
                status->setText(tr("%1 · %2").arg(QFileInfo(path).fileName(), text(found.error().message)));
                return false;
            }
            for (const auto& use : *found) {
                const auto source = std::ranges::find(draft, use.location.documentId, &Document::id);
                const auto sourcePath = sources->paths.at(source - draft.begin());
                if (!displayed.emplace(sourcePath, use.location.blockId, use.expression).second)
                    continue;
                auto* row = new QTreeWidgetItem(list, {QFileInfo(sourcePath).fileName(), text(use.expression)});
                row->setToolTip(0, sourcePath);
                row->setData(0, Qt::UserRole, text(use.location.documentId));
                row->setData(0, Qt::UserRole + 1, text(use.location.blockId));
            }
            for (std::size_t index = 0; apply && index < draft.size(); ++index) {
                if (draft[index] == sources->documents[index])
                    continue;
                auto& updated = draft[index];
                updated.importedModules.clear();
                const auto sourcePath = sources->paths.at(index);
                if (const auto prior = changes.find(sourcePath); prior != changes.end()) {
                    if (prior->second.updated != updated) {
                        status->setText(tr("Projects disagree on the changes to %1.").arg(sourcePath));
                        return false;
                    }
                    continue;
                }
                QFile file(sourcePath);
                if (!file.open(QIODevice::ReadOnly)) {
                    status->setText(tr("%1 · %2").arg(sourcePath, file.errorString()));
                    return false;
                }
                const auto original = file.readAll();
                if (file.error() != QFile::NoError) {
                    status->setText(tr("%1 · %2").arg(sourcePath, file.errorString()));
                    return false;
                }
                changes.emplace(sourcePath, FileChange{original, std::move(updated)});
            }
        }
        status->setText(tr("%1 matching expressions across %2 project(s).").arg(list->topLevelItemCount()).arg(projects.size()));
        std::vector<QString> written;
        for (const auto& [path, change] : changes) {
            if (const auto result = storage::write(path, change.updated); !result) {
                QString error = result.error();
                for (const auto& previous : written)
                    if (const auto rollback = storage::writeBytes(previous, changes.at(previous).original); !rollback)
                        error += "\n" + tr("Could not restore %1 · %2").arg(previous, rollback.error());
                status->setText(error);
                return false;
            }
            written.push_back(path);
        }
        for (auto& [path, change] : changes)
            if (auto* tab = openTab(path))
                tab->loadRefactoredDocument(std::move(change.updated));
        if (apply)
            showStatus(tr("Renamed %1 in %2 sheet(s).").arg(oldName).arg(changes.size()));
        return true;
    };

    const auto preview = [&] {
        const bool valid = scan(false);
        if (save)
            save->setEnabled(valid);
    };
    connect(include, &QPushButton::clicked, &dialog, [&] {
        const auto selected = QFileDialog::getOpenFileNames(&dialog, tr("Include Projects"), QFileInfo(projectPath_).absolutePath(),
            tr("FlowLang projects (*.project)"));
        for (const auto& path : selected)
            if (!projects.contains(path))
                projects.push_back(path);
        preview();
    });
    connect(list, &QTreeWidget::itemActivated, &dialog, [&](QTreeWidgetItem* item) {
        showSource(item->data(0, Qt::UserRole).toString(), item->data(0, Qt::UserRole + 1).toString());
    });
    if (save)
        connect(save, &QPushButton::clicked, &dialog, [&] {
            if (!validIdentifier(name->text().toStdString())) {
                status->setText(tr("Enter a valid identifier."));
                return;
            }
            if (scan(true))
                dialog.accept();
        });
    preview();
    dialog.exec();
}

void Window::openSheet(const QString& path, const QJsonObject& recovery)
{
    if (path.endsWith(".ui")) {
        openUiLayout(path);
        return;
    }
    if (path.endsWith(".data")) {
        openData(path);
        return;
    }
    if (auto* sheet = openTab(path)) {
        tabs_->setCurrentWidget(sheet);
        return;
    }
    if (QFileInfo(path).isSymLink()) {
        showStatus(tr("Source sheet links are unsupported."));
        return;
    }
    auto document = storage::readDocument(path);
    if (!document && !recovery.isEmpty())
        document = storage::decodeDocument(recovery["document"].toObject());
    if (!document) {
        showStatus(tr("Could not open %1. %2").arg(QFileInfo(path).fileName(), document.error()));
        return;
    }
    auto* sheet = new Sheet(path, std::move(*document), theme_, tabs_);
    sheet->setEditorPreferences(editorPreferences_);
    sheet->setArgumentHints(argumentHints_);
    sheet->setEditingLocked(debugging_);
    syncSheetBreakpoints(*sheet);
    connect(sheet, &Sheet::breakpointChanged, this, [this, sheet](const QString& block, bool enabled) {
        const auto document = text(sheet->document().id);
        if (enabled)
            breakpoints_[document].insert(block, {});
        else
            breakpoints_[document].remove(block);
        breakpointsChanged();
    });
    connect(sheet, &Sheet::breakpointEditRequested, this, [this, sheet](const QString& block) {
        editBreakpoint(text(sheet->document().id), block);
    });
    sheet->setLibraryFactory([this, sheet](QStringView token, std::string_view target, bool configure) {
        return libraryEntry(*sheet, token, target, configure);
    });
    connect(sheet, &Sheet::populateCallActions, this, [this, sheet](QMenu& libraries, QMenu& standard, QMenu& more) {
        QHash<QString, QMenu*> imported;
        QHash<QMenu*, QHash<QString, QMenu*>> nativeCategories;
        QHash<QString, int> counts;
        for (const auto& call : calls_)
            ++counts[text(call.target)];
        QMenu* projectCalls = nullptr;
        for (const auto& call : calls_) {
            auto*& group = call.library.empty() ? projectCalls : imported[text(call.library)];
            if (!group)
                group = call.library.empty() ? more.addMenu(icon(Icon::Function), tr("Project Functions and Methods"))
                    : libraries.addMenu(icon(Icon::Panels), text(call.library));
            auto* destination = group;
            if (!call.signature.nativeCategory.empty()) {
                const auto title = text(call.signature.nativeCategory);
                auto*& category = nativeCategories[group][title];
                if (!category)
                    category = group->addMenu(title);
                destination = category;
            }
            const auto name = text(call.target);
            const auto label = counts[name] > 1 || !call.signature.typeParameters.empty() ? callableSignature(call) : name;
            sheet->addLibraryAction(*destination, icon(callableIcon(call.target)), label, callToken(call));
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
            sheet->addLibraryAction(*group, icon(callableIcon(builtin.name)), name, QStringLiteral("standard:") + name);
        }
    });
    connect(sheet, &Sheet::libraryInserted, this, [this, sheet](const QString& token) {
        QSettings settings;
        if (settings.value("blockMenu/personalized", true).toBool()) {
            auto counts = settings.value("blockMenu/usage").toMap();
            counts.insert(token, counts.value(token).toULongLong() + 1);
            settings.setValue("blockMenu/usage", counts);
        }
        QTimer::singleShot(0, sheet, [this, sheet] {
            if (currentSheet() == sheet)
                focusInsertedBlock();
        });
    });
    histories_.addStack(&sheet->history());
    connect(sheet, &Sheet::symbolRefactorRequested, this, [this, sheet](const QString& block, const QString& field, bool rename) {
        refactorSelection(*sheet, block, field, rename);
    });
    connect(sheet, &Sheet::bindingRefactorRequested, this, [this, sheet](const QString& block, const QString& parameter, bool rename) {
        refactorSelection(*sheet, block, parameter, rename, true);
    });
    connect(sheet, &Sheet::extractRequested, this, &Window::extractFunction);
    connect(sheet, &Sheet::blockSelected, this, &Window::updateProperties);
    connect(sheet, &Sheet::sceneParametersRequested, this, &Window::editSelectedDefinition);
    connect(sheet, &Sheet::openSceneRequested, this, &Window::openScene);
    connect(sheet, &Sheet::sceneReferencesRequested, this, &Window::findSceneReferences);
    connect(sheet, &Sheet::editRequested, this, [this, sheet] {
        const auto* block = sheet->selectedBlock();
        if (const auto* scene = block ? std::get_if<Scene>(&block->content) : nullptr) {
            bool accepted = false;
            const auto name = QInputDialog::getText(this, tr("Rename Scene"), tr("Scene name"), QLineEdit::Normal,
                text(scene->name), &accepted);
            if (accepted)
                renameScene(*sheet, *block, name);
            return;
        }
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
    connect(sheet, &Sheet::documentChanged, this, [this, sheet, outline = sceneOutline(sheet->document())]() mutable {
        if (sheet->document().kind == SheetKind::Tests)
            refreshTests();
        auto updated = sceneOutline(sheet->document());
        if (outline == updated) {
            scheduleDiagnostics();
        } else {
            outline = std::move(updated);
            updateExplorer();
        }
    });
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
    if (!recovery.isEmpty()) {
        if (auto recovered = storage::decodeDocument(recovery["document"].toObject()))
            sheet->restoreRecovery(std::move(*recovered), QByteArray::fromHex(recovery["revision"].toString().toLatin1()));
    }
    scheduleDiagnostics();
}

void Window::closeSheet(int index)
{
    if (debugging_) {
        showStatus(tr("Stop debugging before closing a source sheet."));
        return;
    }
    if (auto* sheet = sheetAt(index); sheet && confirmSave(sheet)) {
        if (!sheet->history().isClean())
            rememberRecoveryDiscard(sheet->path());
        const bool scenes = !sceneOutline(sheet->document()).empty();
        const bool tests = sheet->document().kind == SheetKind::Tests;
        histories_.removeStack(&sheet->history());
        tabs_->removeTab(index);
        sheet->deleteLater();
        if (scenes)
            updateExplorer();
        else if (tests)
            refreshTests();
        saveWorkspace();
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

void Window::showProjectFile()
{
    if (projectPath_.isEmpty() || debugging_)
        return;
    StudioDialog dialog(this);
    dialog.setObjectName("projectFileDialog");
    dialog.setWindowTitle(tr("Project Settings"));
    auto* panel = new QVBoxLayout(&dialog);
    auto* tabs = new QTabWidget(&dialog);
    auto* general = new QWidget(tabs);
    auto* identity = new QFormLayout(general);
    auto* name = new QLineEdit(text(project_.name), general);
    name->setObjectName("projectSettingsName");
    identity->addRow(tr("Display name"), name);
    auto* path = new QLabel(QDir::toNativeSeparators(projectPath_), general);
    path->setTextFormat(Qt::PlainText);
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    path->setWordWrap(true);
    identity->addRow(tr("Project file"), path);
    tabs->addTab(general, tr("General"));

    const auto window = project_.gameWindow.value_or(GameWindowSettings{});
    auto* windowPage = new QWidget(tabs);
    auto* windowLayout = new QVBoxLayout(windowPage);
    auto* useDefaults = new QCheckBox(tr("Use project window defaults"), windowPage);
    useDefaults->setObjectName("projectGameWindowEnabled");
    useDefaults->setChecked(project_.gameWindow.has_value());
    windowLayout->addWidget(useDefaults);
    auto* windowOptions = new QWidget(windowPage);
    auto* windowForm = new QFormLayout(windowOptions);
    windowForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    windowForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    const auto heading = [&](const QString& title) {
        auto* label = new QLabel(title, windowOptions);
        auto font = label->font();
        font.setBold(true);
        label->setFont(font);
        windowForm->addRow(label);
    };
    const auto dimensions = [&](const QString& label, const char* widthId, const char* heightId, int w, int h) {
        auto* pair = new QWidget(windowOptions);
        auto* row = new QHBoxLayout(pair);
        row->setContentsMargins(0, 0, 0, 0);
        auto* width = new QSpinBox(pair);
        auto* height = new QSpinBox(pair);
        for (auto* spin : {width, height})
            spin->setRange(1, 16384);
        width->setObjectName(widthId);
        width->setAccessibleName(label + tr(" width"));
        width->setValue(w);
        height->setObjectName(heightId);
        height->setAccessibleName(label + tr(" height"));
        height->setValue(h);
        row->addWidget(width, 1);
        row->addWidget(new QLabel(QStringLiteral("×"), pair));
        row->addWidget(height, 1);
        windowForm->addRow(label, pair);
        return std::pair{width, height};
    };
    const auto choice = [&](const QString& label, const char* id, const QStringList& labels, int selected) {
        auto* box = new QComboBox(windowOptions);
        box->setObjectName(id);
        box->addItems(labels);
        box->setCurrentIndex(selected);
        windowForm->addRow(label, box);
        return box;
    };
    heading(tr("Window"));
    auto* gameTitle = new QLineEdit(text(window.title), windowOptions);
    gameTitle->setPlaceholderText(tr("Use the project display name"));
    gameTitle->setObjectName("projectGameWindowTitle");
    windowForm->addRow(tr("Title"), gameTitle);
    const auto [windowWidth, windowHeight] = dimensions(tr("Window size"), "projectGameWindowWidth",
        "projectGameWindowHeight", window.width, window.height);
    QStringList rendererNames;
    for (const auto label : gameRendererLabels)
        rendererNames.push_back(text(label));
    auto* renderer = choice(tr("Renderer"), "projectGameRenderer", rendererNames, int(window.renderer));
    auto* rendererSupport = new QLabel(windowOptions);
    rendererSupport->setObjectName("projectGameRendererSupport");
    rendererSupport->setWordWrap(true);
    rendererSupport->setTextFormat(Qt::PlainText);
    const auto showRendererSupport = [this, renderer, rendererSupport] {
        QStringList details;
        const auto chosen = GameRenderer(renderer->currentIndex());
        for (const auto& id : selectedBuildTargets()) {
            if (const auto* target = findPublishTarget(id)) {
                const auto issue = publishing::rendererIssue(*target, chosen, publishing::isMacBundle(*target, activeBuildProfile()));
                details.push_back(issue.isEmpty() ? tr("%1 · Available").arg(text(target->label)) : issue);
            }
        }
        rendererSupport->setText(details.join(u'\n'));
    };
    connect(renderer, &QComboBox::currentIndexChanged, &dialog, showRendererSupport);
    showRendererSupport();
    windowForm->addRow(tr("Publishing support"), rendererSupport);
    auto* windowMode = choice(tr("Startup mode"), "projectGameWindowMode", {tr("Windowed"), tr("Maximized"),
        tr("Borderless Windowed"), tr("Desktop Fullscreen"), tr("Exclusive Fullscreen")}, int(window.mode));
    windowMode->setToolTip(tr("Desktop Fullscreen uses the current display resolution. Exclusive Fullscreen requests a display mode near the window size."));
    auto* display = new QSpinBox(windowOptions);
    display->setObjectName("projectGameWindowDisplay");
    display->setRange(0, 99);
    display->setSpecialValueText(tr("Automatic"));
    display->setValue(window.display);
    display->setToolTip(tr("Display numbers start at 1. Native Wayland selects the display except in exclusive fullscreen."));
    windowForm->addRow(tr("Startup display"), display);
    auto* backend = choice(tr("Linux window system"), "projectGameWindowLinuxBackend", {tr("Automatic"),
        tr("Prefer X11/XWayland"), tr("X11/XWayland Only"), tr("Native Wayland Only")}, int(window.linuxBackend));
    backend->setToolTip(tr("Prefer X11/XWayland falls back to Wayland when X11 is unavailable."));
    auto* flags = new QWidget(windowOptions);
    auto* flagRow = new QHBoxLayout(flags);
    flagRow->setContentsMargins(0, 0, 0, 0);
    const auto flag = [&](const QString& label, const char* id, bool enabled) {
        auto* box = new QCheckBox(label, flags);
        box->setObjectName(id);
        box->setChecked(enabled);
        flagRow->addWidget(box);
        return box;
    };
    auto* resizable = flag(tr("Resizable"), "projectGameWindowResizable", window.resizable);
    auto* highDpi = flag(tr("High DPI"), "projectGameWindowHighDpi", window.highDpi);
    auto* vsync = flag(tr("VSync"), "projectGameWindowVSync", window.vsync);
    flagRow->addStretch(1);
    windowForm->addRow(tr("Options"), flags);
    heading(tr("Viewport"));
    const auto [viewportWidth, viewportHeight] = dimensions(tr("Viewport size"), "projectGameViewportWidth",
        "projectGameViewportHeight", window.viewportWidth, window.viewportHeight);
    auto* scale = choice(tr("Scale mode"), "projectGameViewportScale", {tr("None"), tr("Pixel Perfect"),
        tr("Fit"), tr("Fill"), tr("Stretch")}, int(window.scale));
    scale->setToolTip(tr("None uses the viewport at native size. Pixel Perfect uses whole-number scaling and crops when smaller. Fit adds bars, Fill crops, and Stretch fills the window."));
    const QStringList filters{tr("Crisp"), tr("Smooth")};
    auto* viewportFilter = choice(tr("Viewport filtering"), "projectGameViewportFilter", filters, int(window.viewportFilter));
    auto* textureFilter = choice(tr("Default texture filtering"), "projectGameTextureFilter", filters, int(window.textureFilter));
    std::uint32_t barColor = window.bars;
    auto* bars = new QPushButton(QColor::fromRgb(barColor >> 8).name(), windowOptions);
    bars->setObjectName("projectGameLetterboxColor");
    connect(bars, &QPushButton::clicked, &dialog, [&] {
        const auto color = QColorDialog::getColor(QColor::fromRgb(barColor >> 8), &dialog, tr("Letterbox Color"));
        if (color.isValid()) {
            barColor = (color.rgb() << 8) | 0xff;
            bars->setText(color.name());
        }
    });
    windowForm->addRow(tr("Letterbox color"), bars);
    windowOptions->setEnabled(useDefaults->isChecked());
    connect(useDefaults, &QCheckBox::toggled, windowOptions, &QWidget::setEnabled);
    auto* windowScroll = new QScrollArea(windowPage);
    windowScroll->setWidgetResizable(true);
    windowScroll->setFrameShape(QFrame::NoFrame);
    windowScroll->setWidget(windowOptions);
    windowLayout->addWidget(windowScroll, 1);
    tabs->addTab(windowPage, tr("Window / Viewport"));

    auto* publishing = new QWidget(tabs);
    auto* options = new QVBoxLayout(publishing);
    auto* bundle = new QCheckBox(tr("Pack registered assets when publishing"), publishing);
    bundle->setObjectName("projectSettingsBundleAssets");
    bundle->setChecked(project_.bundleAssets);
    options->addWidget(bundle);
    auto* profiles = new QListWidget(publishing);
    profiles->setObjectName("projectSettingsBuildProfiles");
    for (const auto& profile : project_.buildProfiles)
        profiles->addItem(text(profile.name));
    options->addWidget(new QLabel(tr("Build profiles"), publishing));
    options->addWidget(profiles);
    auto* editProfiles = new QPushButton(tr("Configure Build Profiles…"), publishing);
    options->addWidget(editProfiles, 0, Qt::AlignLeft);
    tabs->addTab(publishing, tr("Publishing"));

    auto* resources = new QWidget(tabs);
    auto* index = new QVBoxLayout(resources);
    auto* files = new QTreeWidget(resources);
    files->setHeaderHidden(true);
    const auto showFiles = [&](const QString& title, const std::vector<std::string>& paths) {
        auto* section = new QTreeWidgetItem(files, {title});
        section->setIcon(0, icon(Icon::Folder));
        for (const auto& path : paths)
            new QTreeWidgetItem(section, {text(path)});
        section->setExpanded(true);
    };
    showFiles(tr("Source sheets"), project_.sheets);
    showFiles(tr("Module imports"), project_.imports);
    showFiles(tr("Data tables"), project_.dataFiles);
    showFiles(tr("UI layouts"), project_.uiFiles);
    showFiles(tr("Registered assets"), project_.assets);
    index->addWidget(files);
    tabs->addTab(resources, tr("Files"));
    panel->addWidget(tabs, 1);
    auto* status = new QLabel(&dialog);
    status->setObjectName("projectSettingsStatus");
    status->setWordWrap(true);
    panel->addWidget(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    auto* reveal = buttons->addButton(tr("Reveal Containing Folder"), QDialogButtonBox::ActionRole);
    connect(reveal, &QPushButton::clicked, &dialog, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(projectPath_).absolutePath()));
    });
    const auto save = [&] {
        auto updated = project_;
        updated.name = name->text().trimmed().toStdString();
        updated.bundleAssets = bundle->isChecked();
        if (useDefaults->isChecked()) {
            updated.gameWindow = GameWindowSettings{gameTitle->text().trimmed().toStdString(), windowWidth->value(),
                windowHeight->value(), viewportWidth->value(), viewportHeight->value(), WindowMode(windowMode->currentIndex()),
                ViewportScale(scale->currentIndex()), ImageFilter(viewportFilter->currentIndex()),
                ImageFilter(textureFilter->currentIndex()), resizable->isChecked(), highDpi->isChecked(),
                vsync->isChecked(), barColor, LinuxWindowBackend(backend->currentIndex()), display->value(),
                GameRenderer(renderer->currentIndex())};
        } else {
            updated.gameWindow.reset();
        }
        if (auto result = storage::write(projectPath_, updated); !result) {
            status->setText(result.error());
            return false;
        }
        project_ = std::move(updated);
        setWindowTitle(tr("FlowLang Studio — %1").arg(text(project_.name)));
        updateExplorer();
        return true;
    };
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (save())
            dialog.accept();
    });
    connect(editProfiles, &QPushButton::clicked, &dialog, [&] {
        if (save())
            dialog.done(2);
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    panel->addWidget(buttons);
    dialog.resize(QSize(720, 655).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
    if (dialog.exec() == 2)
        editBuildProfiles();
}

void Window::populateAddMenu(QMenu& menu)
{
    menu.addActions({newSheetAction_, newFunctionAction_, newTypesAction_, newSceneAction_, newTestAction_, newModuleAction_, newDataAction_, newUiAction_});
    menu.addSeparator();
    menu.addActions({importModuleAction_, nativeHeaderAction_, registerDataAction_, registerUiAction_, registerAssetAction_, newPixelArtAction_});
    menu.addSeparator();
    menu.addAction(dependencyAction_);
}

void Window::organizeExplorerFile(const QString& entry, const QString& category, const QString& folder)
{
    if (debugging_ || publishingBatch_)
        return;
    auto updated = project_;
    if (category == "assets") {
        const auto file = std::ranges::find(updated.assets, entry.toStdString());
        if (file == updated.assets.end())
            return;
        const auto relative = (folder.isEmpty() ? QStringLiteral("assets") : folder) + '/' + QFileInfo(entry).fileName();
        if (relative != entry) {
            const auto original = sheetPath(*file);
            *file = relative.toStdString();
            const auto destination = sheetPath(*file);
            relocateProjectFile(original, destination, std::move(updated), true);
        }
        return;
    }
    for (auto& item : updated.explorerFolders)
        std::erase(item.files, entry.toStdString());
    {
        const auto it = std::ranges::find_if(updated.explorerFolders, [&](const auto& item) {
            return item.category == category.toStdString() && item.path == folder.toStdString();
        });
        if (it == updated.explorerFolders.end())
            updated.explorerFolders.push_back({category.toStdString(), folder.toStdString(), {entry.toStdString()}});
        else
            it->files.push_back(entry.toStdString());
    }
    if (auto saved = storage::write(projectPath_, updated); !saved) {
        diagnosticFor("FL106", saved.error());
        return;
    }
    project_ = std::move(updated);
    updateExplorer();
}

void Window::newExplorerFolder(const QString& category, const QString& parent)
{
    const auto name = promptFileName(this, tr("New Folder"), {}, tr("Folder name"));
    if (name.isEmpty())
        return;
    if (name == "." || name == ".." || name.contains('/') || name.contains(QChar(92)) ||
        std::ranges::any_of(name, [](QChar ch) { return QStringLiteral("<>:\"|?*").contains(ch); })) {
        showStatus(tr("Enter one valid folder name."));
        return;
    }
    const auto path = parent.isEmpty() ? name : parent + '/' + name;
    auto updated = project_;
    if (category == "assets") {
        const auto relative = path.startsWith("assets/") ? path : QStringLiteral("assets/") + path;
        const QDir root(QFileInfo(projectPath_).absolutePath());
        auto component = root;
        for (const auto& part : relative.split('/')) {
            const QFileInfo next(component.filePath(part));
            if (next.isSymLink() || (!next.isDir() && !component.mkdir(part))) {
                diagnosticFor("FL107", tr("Could not create asset folder %1.").arg(relative));
                return;
            }
            component.cd(part);
        }
    } else {
        updated.explorerFolders.push_back({category.toStdString(), path.toStdString(), {}});
        if (auto saved = storage::write(projectPath_, updated); !saved) {
            diagnosticFor("FL106", saved.error());
            return;
        }
        project_ = std::move(updated);
    }
    updateExplorer();
}

void Window::showExplorerMenu(const QPoint& position)
{
    auto* item = explorer_->itemAt(position);
    QMenu menu(this);
    if (projectPath_.isEmpty()) {
        menu.addAction(tr("New Project…"), this, &Window::newProject);
        menu.addAction(tr("Open Project…"), this, &Window::openProject);
    } else {
        const auto path = item ? item->data(0, Qt::UserRole).toString() : QString{};
        const auto entry = item ? item->data(0, Qt::UserRole + 2).toString().toStdString() : std::string{};
        const bool asset = item && item->data(0, Qt::UserRole + 1).toBool();
        const auto category = item ? item->data(0, Qt::UserRole + 6).toString() : QString{};
        if (!debugging_ && !publishingBatch_ && !category.isEmpty() && path.isEmpty()) {
            const auto folder = item->data(0, Qt::UserRole + 7).toString();
            menu.addAction(icon(Icon::Folder), tr("New Folder…"), this, [this, category, folder] {
                newExplorerFolder(category, folder);
            });
            if (category == "assets")
                menu.addAction(browseAssetsAction_);
            if (category == "assets")
                menu.addAction(tr("Register Asset…"), this, [this, item] {
                    explorer_->setCurrentItem(item);
                    registerAsset();
                });
            menu.addSeparator();
        }
        if (!path.isEmpty()) {
            const auto kind = asset ? ExplorerFile::Asset : path.endsWith(".data") ? ExplorerFile::Data :
                path.endsWith(".ui") ? ExplorerFile::Ui :
                sheetKind(path.toStdString()) == SheetKind::Module ? ExplorerFile::Module : ExplorerFile::Sheet;
            menu.addAction(asset ? tr("Preview") : tr("Open"), this, [this, path, asset] {
                if (asset)
                    previewAsset(path);
                else
                    openSheet(path);
            });
            if (asset)
                menu.addAction(tr("Find Asset Uses…"), this, [this, entry] { findAssetUses(text(entry)); });
            if (asset && !debugging_ && QImageReader(path).canRead())
                menu.addAction(icon(Icon::Pencil), tr("Edit Pixel Art…"), this, [this, path] { openPixelArt(path); });
            const auto sceneBlock = item->data(0, Qt::UserRole + 4).toString();
            if (!asset && (sheetKind(path.toStdString()) == SheetKind::Scene || !sceneBlock.isEmpty())) {
                auto* runScene = menu.addAction(tr("Run from This Scene"), this, [this, path, sceneBlock] {
                    runFromScene(path, sceneBlock);
                });
                runScene->setEnabled(hostRunEnabled() && runner_.state() == QProcess::NotRunning);
            }
            menu.addAction(tr("Reveal Containing Folder"), this, [path] {
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
            });
            if (!debugging_ && !entry.empty()) {
                menu.addSeparator();
                const QFileInfo entryFile(path);
                const QDir root(QFileInfo(projectPath_).canonicalPath());
                const auto relative = root.relativeFilePath(entryFile.canonicalFilePath());
                const bool owned = !relative.isEmpty() && !relative.startsWith("../") &&
                    QDir::isRelativePath(relative) && !entryFile.isSymLink();
                if (owned) {
                    menu.addAction(tr("Rename File…"), this, [=, this] {
                        changeExplorerFile(path, entry, kind, ExplorerEdit::Rename);
                    });
                    menu.addAction(tr("Move File…"), this, [=, this] {
                        changeExplorerFile(path, entry, kind, ExplorerEdit::Move);
                    });
                    if (kind != ExplorerFile::Module)
                        menu.addAction(tr("Move File to Trash…"), this, [=, this] {
                            changeExplorerFile(path, entry, kind, ExplorerEdit::Trash);
                        });
                }
                const auto remove = asset ? tr("Unregister Asset") : kind == ExplorerFile::Module ? tr("Remove Project Import") : tr("Remove from Project");
                menu.addAction(remove, this, [=, this] { changeExplorerFile(path, entry, kind, ExplorerEdit::Unregister); });
            }
        } else {
            menu.addAction(tr("Reveal Project Folder"), this, [this] {
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(projectPath_).absolutePath()));
            });
            menu.addAction(projectFileAction_);
            if (!debugging_) {
                menu.addSeparator();
                populateAddMenu(*menu.addMenu(icon(Icon::Add), tr("Add")));
                menu.addAction(dependenciesAction_);
                menu.addSeparator();
                auto* bundle = menu.addAction(tr("Include Assets When Publishing"));
                bundle->setCheckable(true);
                bundle->setChecked(project_.bundleAssets);
                connect(bundle, &QAction::toggled, this, [this](bool enabled) {
                    auto updated = project_;
                    updated.bundleAssets = enabled;
                    if (auto saved = storage::write(projectPath_, updated); !saved)
                        diagnosticFor("FL106", saved.error());
                    else
                        project_ = std::move(updated);
                });
            }
        }
    }
    menu.exec(explorer_->viewport()->mapToGlobal(position));
}

void Window::changeExplorerFile(const QString& path, const std::string& entry, ExplorerFile kind, ExplorerEdit operation)
{
    const bool rename = operation == ExplorerEdit::Rename;
    const bool move = operation == ExplorerEdit::Move;
    const bool trash = operation == ExplorerEdit::Trash;
    auto* sheet = openTab(path);
    auto updated = project_;
    auto& entries = kind == ExplorerFile::Asset ? updated.assets : kind == ExplorerFile::Module ? updated.imports :
        kind == ExplorerFile::Data ? updated.dataFiles : kind == ExplorerFile::Ui ? updated.uiFiles : updated.sheets;
    const auto found = std::ranges::find(entries, entry);
    if (found == entries.end())
        return;
    if (rename || move) {
        const QFileInfo file(path);
        const QDir projectRoot(QFileInfo(projectPath_).absolutePath());
        bool accepted = false;
        const auto name = move ? QInputDialog::getText(this, tr("Move Project File"),
            tr("New path relative to the project folder"), QLineEdit::Normal, text(entry), &accepted).trimmed() :
            promptFileName(this, tr("Rename File"), file.fileName());
        if (name.isEmpty() || (move && !accepted))
            return;
        if (rename && (name.contains('/') || name.contains(QChar(92)))) {
            showStatus(tr("Enter a file name without a folder, or use Move File."));
            return;
        }
        const auto relative = move ? name : projectRoot.relativeFilePath(file.absoluteDir().filePath(name));
        if (relative == text(entry))
            return;
        if (kind != ExplorerFile::Asset && QFileInfo(relative).suffix() != file.suffix()) {
            showStatus(tr("Keep the file's .%1 extension.").arg(file.suffix()));
            return;
        }
        for (auto& folder : updated.explorerFolders)
            std::ranges::replace(folder.files, entry, relative.toStdString());
        *found = relative.toStdString();
        relocateProjectFile(path, projectRoot.filePath(relative), std::move(updated), kind == ExplorerFile::Asset);
        return;
    }
    if (trash && QMessageBox::question(this, tr("Move File to Trash"), tr("Move %1 to the system trash?").arg(QFileInfo(path).fileName()),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    if (sheet && !confirmSave(sheet))
        return;
    entries.erase(found);
    for (auto& folder : updated.explorerFolders)
        std::erase(folder.files, entry);
    if (kind == ExplorerFile::Module)
        if (const auto sources = projectSources(&updated))
            std::erase_if(updated.nativeVersions, [&](const Project::NativeVersion& pin) {
                return std::ranges::none_of(sources->documents, [&](const Document& document) {
                    return document.native && document.module == pin.module;
                });
            });
    if (const auto saved = storage::write(projectPath_, updated); !saved) {
        diagnosticFor("FL106", saved.error());
        return;
    }
    if (trash && !QFile::moveToTrash(path)) {
        const auto rolledBack = storage::write(projectPath_, project_);
        if (!rolledBack) {
            project_ = std::move(updated);
            updateExplorer();
        }
        diagnosticFor("FL106", tr("Could not move %1 to the trash.").arg(path) +
            (rolledBack ? QString{} : tr(" The project entry was removed. %1").arg(rolledBack.error())));
        return;
    }
    project_ = std::move(updated);
    if (sheet) {
        rememberRecoveryDiscard(path);
        histories_.removeStack(&sheet->history());
        tabs_->removeTab(tabs_->indexOf(sheet));
        sheet->deleteLater();
    }
    updateExplorer();
    updateProperties();
    saveWorkspace();
}

void Window::updateExplorer()
{
    scheduleDiagnostics();
    explorer_->clear();
    refreshTests();
    if (projectPath_.isEmpty())
        return;
    auto* root = new QTreeWidgetItem(explorer_, {text(project_.name)});
    root->setToolTip(0, projectPath_);
    root->setIcon(0, icon(Icon::Brand));
    QHash<QString, QTreeWidgetItem*> categories;
    const auto section = [&](const QString& key, const QString& label, Icon glyph) {
        auto* category = new QTreeWidgetItem(root, {label});
        category->setIcon(0, icon(glyph));
        category->setData(0, Qt::UserRole + 6, key);
        category->setFlags((category->flags() | Qt::ItemIsDropEnabled) & ~Qt::ItemIsDragEnabled);
        category->setExpanded(true);
        categories.insert(key, category);
        return category;
    };
    const auto ensureFolders = [&](QTreeWidgetItem* category, const QString& path) {
        const auto key = category->data(0, Qt::UserRole + 6);
        QString prefix;
        for (const auto& part : path.split('/', Qt::SkipEmptyParts)) {
            prefix = prefix.isEmpty() ? part : prefix + '/' + part;
            QTreeWidgetItem* folder = nullptr;
            for (int j = 0; j < category->childCount(); ++j) {
                auto* child = category->child(j);
                if (child->data(0, Qt::UserRole + 7).toString() == prefix) {
                    folder = child;
                    break;
                }
            }
            if (!folder) {
                folder = new QTreeWidgetItem(category, {part});
                folder->setIcon(0, icon(Icon::Folder));
                folder->setData(0, Qt::UserRole + 6, key);
                folder->setData(0, Qt::UserRole + 7, prefix);
                folder->setFlags((folder->flags() | Qt::ItemIsDropEnabled) & ~Qt::ItemIsDragEnabled);
                folder->setExpanded(true);
            }
            category = folder;
        }
        return category;
    };
    const auto inFolder = [&](QTreeWidgetItem* category, const QString& file) {
        const auto key = category->data(0, Qt::UserRole + 6).toString().toStdString();
        for (const auto& folder : project_.explorerFolders)
            if (folder.category == key && std::ranges::find(folder.files, file.toStdString()) != folder.files.end())
                return ensureFolders(category, text(folder.path));
        const auto separator = file.lastIndexOf('/');
        return separator < 0 ? category : ensureFolders(category, file.first(separator));
    };
    auto* sheets = section("sheets", tr("Event Sheets"), Icon::Folder);
    auto* types = section("types", tr("Types"), Icon::Folder);
    auto* functions = section("functions", tr("Functions"), Icon::Function);
    auto* scenes = section("scenes", tr("Scenes"), Icon::Panels);
    auto* tests = section("tests", tr("Tests"), Icon::Compare);
    for (const auto& file : project_.sheets) {
        const bool isTypes = sheetKind(file) == SheetKind::Types;
        const bool isScene = sheetKind(file) == SheetKind::Scene;
        const auto path = sheetPath(file);
        const bool isFunctions = sheetKind(file) == SheetKind::Functions;
        const bool isTest = sheetKind(file) == SheetKind::Tests;
        auto* category = isTest ? tests : isScene ? scenes : isTypes ? types : isFunctions ? functions : sheets;
        if (!isTypes && !isScene && !isFunctions && !isTest) {
            const auto* open = openTab(path);
            const auto loaded = open ? std::expected<Document, QString>(open->document()) : storage::readDocument(path);
            if (loaded)
                for (const auto& [block, name] : sceneOutline(*loaded)) {
                    auto* entry = new QTreeWidgetItem(scenes, {text(name)});
                    entry->setIcon(0, icon(Icon::Flag));
                    entry->setToolTip(0, text(file));
                    entry->setData(0, Qt::UserRole, path);
                    entry->setData(0, Qt::UserRole + 4, text(block));
                }
            if (loaded && std::ranges::any_of(loaded->blocks, [](const Block& block) {
                    return std::holds_alternative<Routine>(block.content);
                }) && std::ranges::none_of(loaded->blocks, [](const Block& block) {
                    return std::holds_alternative<ApplicationStart>(block.content);
                }))
                category = functions;
        }
        auto* item = new QTreeWidgetItem(inFolder(category, text(file)), {QFileInfo(path).fileName()});
        item->setData(0, Qt::UserRole + 6, category->data(0, Qt::UserRole + 6));
        item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
        item->setData(0, Qt::UserRole, path);
        item->setData(0, Qt::UserRole + 2, text(file));
        item->setIcon(0, icon(isScene ? Icon::Flag : Icon::File));
        if (isScene) {
            const auto* open = openTab(path);
            const auto loaded = open ? std::expected<Document, QString>(open->document()) : storage::readDocument(path);
            if (loaded) {
                const auto outline = sceneOutline(*loaded);
                if (!outline.empty()) {
                    item->setData(0, Qt::UserRole + 4, text(outline.front().first));
                    item->setToolTip(0, text(outline.front().second));
                }
            }
        }
    }
    {
        auto* modules = section("modules", tr("Modules"), Icon::Folder);
        const auto addModule = [&](const QString& path, const QString& title) {
            const auto registered = std::ranges::find_if(project_.imports, [&](const auto& name) {
                return path == sheetPath(name) || path == QFileInfo(sheetPath(name)).canonicalFilePath();
            });
            auto* item = new QTreeWidgetItem(registered == project_.imports.end() ? modules :
                inFolder(modules, text(*registered)), {title});
            item->setData(0, Qt::UserRole + 6, "modules");
            item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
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
                if (module.kind == SheetKind::Module && !module.generatedData)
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
    {
        auto* data = section("data", tr("Data Tables"), Icon::Panels);
        for (const auto& name : project_.dataFiles) {
            auto* item = new QTreeWidgetItem(inFolder(data, text(name)), {QFileInfo(text(name)).fileName()});
            item->setData(0, Qt::UserRole + 6, "data");
            item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
            item->setIcon(0, icon(Icon::Panels));
            item->setData(0, Qt::UserRole, sheetPath(name));
            item->setData(0, Qt::UserRole + 2, text(name));
        }
        data->setExpanded(true);
    }
    {
        auto* layouts = section("ui", tr("UI Layouts"), Icon::Panels);
        for (const auto& name : project_.uiFiles) {
            auto* item = new QTreeWidgetItem(inFolder(layouts, text(name)), {QFileInfo(text(name)).fileName()});
            item->setData(0, Qt::UserRole + 6, "ui");
            item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
            item->setIcon(0, icon(Icon::Panels));
            item->setData(0, Qt::UserRole, sheetPath(name));
            item->setData(0, Qt::UserRole + 2, text(name));
        }
        layouts->setExpanded(true);
    }
    {
        auto* assets = section("assets", tr("Assets"), Icon::Folder);
        const QDir projectRoot(QFileInfo(projectPath_).absolutePath());
        QDirIterator folders(projectRoot.filePath("assets"),
            QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (folders.hasNext())
            ensureFolders(assets, projectRoot.relativeFilePath(folders.next()));
        for (const auto& name : project_.assets) {
            const auto path = sheetPath(name);
            auto* item = new QTreeWidgetItem(inFolder(assets, text(name)), {QFileInfo(text(name)).fileName()});
            item->setIcon(0, icon(Icon::File));
            item->setToolTip(0, path);
            item->setData(0, Qt::UserRole, path);
            item->setData(0, Qt::UserRole + 1, true);
            item->setData(0, Qt::UserRole + 2, text(name));
            item->setData(0, Qt::UserRole + 6, "assets");
            item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
        }
        assets->setExpanded(true);
    }
    for (const auto& folder : project_.explorerFolders)
        if (auto* category = categories.value(text(folder.category)))
            ensureFolders(category, text(folder.path));
    root->setExpanded(true);
    sheets->setExpanded(true);
}

Sheet* Window::currentSheet() const
{
    return workspace_->currentWidget() == tabs_ ? sheetAt(tabs_->currentIndex()) : nullptr;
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
    const bool running = runner_.state() != QProcess::NotRunning || testSources_.has_value();
    const bool publishing = publishingBatch_;
    const bool canRun = hostRunEnabled() && publishedRunner_.state() == QProcess::NotRunning;
    projectAddMenu_->setEnabled(projectOpen);
    projectFileAction_->setEnabled(projectOpen && !debugging_);
    newSceneAction_->setEnabled(projectOpen && !debugging_);
    registerAssetAction_->setEnabled(projectOpen && !debugging_);
    browseAssetsAction_->setEnabled(projectOpen);
    newPixelArtAction_->setEnabled(projectOpen && !debugging_ && !publishing);
    newSheetAction_->setEnabled(projectOpen && !debugging_);
    newTypesAction_->setEnabled(projectOpen && !debugging_);
    newFunctionAction_->setEnabled(projectOpen && !debugging_);
    newTestAction_->setEnabled(projectOpen && !debugging_);
    updateTestActions();
    newModuleAction_->setEnabled(projectOpen && !debugging_);
    importModuleAction_->setEnabled(projectOpen && !debugging_);
    dependenciesAction_->setEnabled(projectOpen && !debugging_);
    nativeHeaderAction_->setEnabled(projectOpen && !debugging_);
    newDataAction_->setEnabled(projectOpen && !debugging_);
    newUiAction_->setEnabled(projectOpen && !debugging_);
    registerUiAction_->setEnabled(projectOpen && !debugging_);
    registerDataAction_->setEnabled(projectOpen && !debugging_);
    dependencyAction_->setEnabled(projectOpen && !debugging_ && sheet && sheet->document().kind == SheetKind::Module);
    saveAction_->setEnabled(sheet);
    saveAllAction_->setEnabled(tabs_->count() > 0);
    deleteAction_->setEnabled(canEdit);
    moveUpAction_->setEnabled(canEdit);
    moveDownAction_->setEnabled(canEdit);
    runAction_->setEnabled(projectOpen && (debugPaused_ || (canRun && !running)));
    runWithoutDebuggingAction_->setEnabled(projectOpen && canRun && !running);
    runAction_->setText(debugPaused_ ? tr("Continue") : tr("Run"));
    debugAction_->setEnabled(projectOpen && canRun && !running && !publishing);
    debugFromStartAction_->setEnabled(debugAction_->isEnabled());
    profileAction_->setEnabled(projectOpen && canRun && !running && !publishing);
    const bool canBreak = sheet && sheet->canBreakAt(sheet->selectedId());
    breakpointAction_->setEnabled(canBreak);
    editBreakpointAction_->setEnabled(canBreak);
    pauseAction_->setEnabled(debugging_ && running && !debugPaused_ && !pauseRequested_);
    for (auto* action : {continueAction_, stepIntoAction_, stepOverAction_})
        action->setEnabled(debugPaused_);
    stepOutAction_->setEnabled(debugPaused_ && debugDepth_ > 1);
    stopAction_->setEnabled(running);
    stopAction_->setVisible(running);
    buildAction_->setEnabled(projectOpen && !publishing && !debugging_);
    const bool runningProduct = publishedRunner_.state() != QProcess::NotRunning;
    publishAction_->setEnabled(projectOpen && !publishing && !debugging_ && !testSources_ && !runningProduct);
    publishReportAction_->setEnabled(!publishing && !publishedProducts_.isEmpty());
    runPublishedAction_->setEnabled(!runningProduct && !publishing && !running &&
        std::ranges::any_of(publishedProducts_, &PublishedProduct::host));
    stopPublishedAction_->setEnabled(runningProduct);
    publishTarget_->setEnabled(!publishing && !debugging_);
    buildProfilesButton_->defaultAction()->setEnabled(projectOpen && !publishing && !debugging_);
}

std::expected<std::vector<Document>, QString> Window::sourceDocuments() const
{
    const auto* sheet = currentSheet();
    const bool testSheet = sheet && sheet->document().kind == SheetKind::Tests;
    return projectSources(nullptr, {}, nullptr, testSheet)
        .transform([](storage::Sources&& sources) { return std::move(sources.documents); });
}

std::expected<storage::Sources, QString> Window::projectSources(const Project* project,
    const QString& draftPath, const Document* draft, bool includeTests) const
{
    return storage::loadSources(projectPath_, project ? *project : project_,
        [this, &draftPath, draft](const QString& path) -> std::expected<Document, QString> {
        if (draft && path == draftPath)
            return *draft;
        if (const auto* sheet = openTab(path))
            return sheet->document();
        return storage::readDocument(path);
    }, includeTests);
}

void Window::scheduleDiagnostics()
{
    ++diagnosticGeneration_;
    liveDiagnostic_.reset();
    resolvedCalls_.clear();
    updateDiagnosticDisplay();
    if (!projectPath_.isEmpty())
        diagnosticTimer_.start(220);
}

void Window::startDiagnostics()
{
    if (diagnosticWork_.valid())
        return;
    auto sources = sourceDocuments();
    for (int index = problems_->count() - 1; index >= 0; --index)
        if (problems_->item(index)->data(Qt::UserRole + 2).isValid())
            delete problems_->takeItem(index);
    if (!sources) {
        auto item = std::make_unique<QListWidgetItem>(tr("FL106  %1").arg(sources.error()));
        if (dataDiagnostic(*item, sources.error()))
            problems_->addItem(item.release());
        return;
    }
    runningDiagnosticGeneration_ = diagnosticGeneration_;
    diagnosticWork_ = std::async(std::launch::async, [documents = std::move(*sources)]() -> LiveAnalysis {
        LiveAnalysis result;
        std::vector<Diagnostic> errors;
        auto program = analyze(documents, false, nullptr, nullptr, &errors, &result.expressionHints);
        if (program)
            result.calls = std::move(program->resolvedCalls);
        else
            result.error = std::move(program.error());
        return result;
    });
    diagnosticPoll_.start();
}

void Window::updateDiagnosticDisplay()
{
    for (int index = 0; index < tabs_->count(); ++index) {
        auto* sheet = sheetAt(index);
        if (liveDiagnostic_ && sheet->document().id == liveDiagnostic_->location.documentId)
            sheet->setLiveDiagnostic(text(liveDiagnostic_->location.blockId), localizeDiagnostic(text(liveDiagnostic_->message)),
                liveDiagnostic_->expression ? QVariant(text(*liveDiagnostic_->expression)) : QVariant{});
        else
            sheet->setLiveDiagnostic({}, {});
    }
    const auto* sheet = currentSheet();
    const bool flagged = liveDiagnostic_ && sheet && liveDiagnostic_->location.documentId == sheet->document().id &&
        liveDiagnostic_->location.blockId == sheet->selectedId();
    liveDiagnosticText_->setVisible(flagged);
    if (flagged)
        liveDiagnosticText_->setText(localizeDiagnostic(text(liveDiagnostic_->message)));
}

std::optional<Program> Window::compile()
{
    commitProperties();
    problems_->clear();
    const auto documents = projectSources();
    if (!documents) {
        diagnosticFor("FL201", documents.error());
        return std::nullopt;
    }
    std::vector<Diagnostic> errors;
    auto program = analyze(documents->documents, false, nullptr, nullptr, &errors);
    if (!program) {
        for (const auto& error : errors)
            showDiagnostic(error);
        return std::nullopt;
    }
    return std::move(*program);
}

void Window::build()
{
    const auto program = compile();
    if (!program)
        return;
    const auto targets = selectedBuildTargets();
    std::size_t built = 0;
    outputDock_->show();
    outputDock_->raise();
    for (const auto& id : targets) {
        const auto* target = findPublishTarget(id);
        if (!target) {
            diagnosticFor("FL202", tr("Unknown build target %1.").arg(text(id)));
            continue;
        }
        const auto object = emitNativeObject(*program, target->triple);
        if (!object) {
            diagnosticFor("FL202", tr("%1 · %2").arg(text(target->label), text(object.error())));
            continue;
        }
        ++built;
        writeOutput(tr("Built %1 native object (%2 bytes).\n").arg(text(target->label)).arg(object->size()));
    }
    showStatus(built == targets.size() ? tr("Build succeeded for %1 target(s).").arg(built) :
        tr("Built %1 of %2 targets. See Problems for details.").arg(built).arg(targets.size()));
}

void Window::run()
{
    if (debugPaused_)
        debuggerCommand(QStringLiteral("continue"));
    else
        startRun(false, false, nullptr, false, true);
}

void Window::startRun(bool debugging, bool profiling, const RunScenes* preview, bool temporarySaves, bool honorBreakpoints,
                      bool breakOnEntry)
{
    if (runner_.state() != QProcess::NotRunning || (!activeTest_ && (testSources_ || !hostRunEnabled())))
        return;
    if (workspace_->currentWidget() == welcome_ && !projectPath_.isEmpty())
        showEditor();
    commitProperties();
    problems_->clear();
    std::optional<storage::Sources> appSources;
    if (!activeTest_) {
        auto loaded = projectSources();
        if (!loaded) {
            diagnosticFor("FL105", loaded.error());
            return;
        }
        appSources = std::move(*loaded);
    }
    const auto* project = activeTest_ ? &*testSources_ : &*appSources;
    if (projectPath_.isEmpty())
        return;
    if (honorBreakpoints)
        debugging = std::ranges::any_of(project->documents, [this](const Document& document) {
            const auto rules = breakpoints_.constFind(text(document.id));
            if (rules == breakpoints_.cend())
                return false;
            for (auto rule = rules->cbegin(); rule != rules->cend(); ++rule) {
                const auto* block = findBlock(document, rule.key().toStdString());
                if (rule->enabled && block && !block->disabled)
                    return true;
            }
            return false;
        });
    if (preview && temporarySaves) {
        previewScratch_ = std::make_unique<QTemporaryDir>();
        if (!previewScratch_->isValid()) {
            previewScratch_.reset();
            diagnosticFor("FL105", tr("Could not create a temporary save directory."));
            return;
        }
    }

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
    if (QSettings().value("output/clearOnRun", true).toBool())
        output_->clear();
    sceneInspectionTree_->clear();
    sceneInspectionStatus_->setText(tr("Waiting for an active scene."));
    QJsonObject request{{"sources", sources}, {"profile", profiling}, {"inspectScenes", !activeTest_ && !profiling},
        {"breakpoints", debugging ? breakpointPayload() : QJsonArray{}}};
    if (!activeTest_ && project_.gameWindow) {
        auto window = *project_.gameWindow;
        if (window.title.empty())
            window.title = project_.name;
        request["gameWindow"] = storage::encodeGameWindow(window);
    }
    if (!activeTest_ && !profiling)
        request["projectCache"] = QFileInfo(projectPath_).fileName();
    if (breakOnEntry)
        request["breakOnEntry"] = true;
    if (activeTest_) {
        request["test"] = testing::selector(*activeTest_);
        request["testScratch"] = testScratch_->path();
        if (debugging) {
            auto points = request["breakpoints"].toArray();
            points.append(testing::selector(*activeTest_));
            request["breakpoints"] = points;
        }
    }
    if (preview) {
        QJsonArray arguments;
        for (const auto& argument : preview->arguments)
            arguments.append(text(argument));
        QJsonObject target{{"name", text(preview->initial)}, {"arguments", arguments}};
        if (previewScratch_)
            target["saveFolder"] = previewScratch_->path();
        request["scenePreview"] = target;
    }
    runPayload_ = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
    consoleInputRow_->hide();
    if (debugging_) {
        setDebugEditingLock(true);
        debugger_->clearFrames(tr("Compiling debug build…"));
        debuggerDock_->show();
        debuggerDock_->raise();
    } else if (profiling) {
        profiler_->clear();
        profilerDock_->show();
        profilerDock_->raise();
    } else if (!activeTest_) {
        const auto panel = QSettings().value("run/startupPanel", "current").toString();
        auto* dock = panel == "output" ? outputDock_ : panel == "debugger" ? debuggerDock_ :
            panel == "sceneInspector" ? sceneInspectorDock_ : nullptr;
        if (dock) {
            dock->show();
            dock->raise();
        }
    }
    runner_.setWorkingDirectory(QFileInfo(projectPath_).absolutePath());
    const auto installedRunner = publishing::runnerPath();
    runner_.start(installedRunner.isEmpty() ? QString::fromUtf8(FLOWLANG_RUNNER_PATH) : installedRunner, debugging ? QStringList{"--debug"} : activeTest_ ? QStringList{"--test"} : QStringList{"--interactive"});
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
        if (line.startsWith("@flowtest ")) {
            if (activeTest_)
                testResults_[{activeTest_->document, activeTest_->block}].failure =
                    QJsonDocument::fromJson(line.sliced(10)).object();
            continue;
        }
        if (line.startsWith("@flowdebug ")) {
            const auto event = QJsonDocument::fromJson(line.sliced(11)).object();
            if (event["event"] == "finished") {
                runner_.closeWriteChannel();
            } else if (debugging_ && event["event"] == "ready") {
                debugger_->clearFrames(tr("Running. Waiting for a breakpoint or Pause."));
            } else if (event["event"] == "logpoint" || event["event"] == "breakpointError") {
                const auto title = event["event"] == "logpoint" ? tr("Logpoint") : tr("Breakpoint error");
                const auto file = debugFiles_.value(event["document"].toString(), event["document"].toString());
                writeOutput(tr("[%1 · %2] %3\n").arg(title, file, event["message"].toString()));
            } else if (event["event"] == "sceneInspection") {
                showSceneInspection(event);
            } else if (event["event"] == "profile") {
                profiler_->setProfile(event);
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
                const bool atBreakpoint = event["reason"] == "breakpoint";
                debugger_->setFrames(frames, debugFiles_, followDebugger_);
                const auto document = current["document"].toString();
                const auto block = current["block"].toString();
                for (int i = 0; i < tabs_->count(); ++i) {
                    auto* sheet = sheetAt(i);
                    sheet->setExecutionBlock(text(sheet->document().id) == document ? block : QString{}, atBreakpoint);
                }
                debuggerDock_->show();
                debuggerDock_->raise();
                const auto detail = current["detail"].toString();
                showStatus(atBreakpoint ? tr("Paused at breakpoint.") :
                    detail.isEmpty() ? tr("Debugger paused.") : detail);
                updateActions();
                if (isMinimized())
                    showNormal();
                raise();
                activateWindow();
                if (!isActiveWindow())
                    QApplication::alert(this);
            }
            continue;
        }
        const auto error = QJsonDocument::fromJson(line).object();
        if (error.contains("code") && error.contains("message")) {
            if (activeTest_) {
                testResults_[{activeTest_->document, activeTest_->block}].failure = error;
                continue;
            }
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
    }
    if (const auto test = std::ranges::find(tests_, document, &testing::Case::document); path.isEmpty() && test != tests_.end())
        path = test->path;
    if (path.isEmpty()) {
        const auto sources = projectSources();
        if (!sources)
            return;
        for (std::size_t i = 0; i < sources->documents.size(); ++i)
            if (text(sources->documents[i].id) == document) {
                path = sources->paths.at(qsizetype(i));
                break;
            }
    }
    if (path.isEmpty())
        return;
    if (path.endsWith(".ui")) {
        openUiLayout(path, block.startsWith("template-") ? block.mid(9) : QString{});
        return;
    }
    openSheet(path);
    if (auto* sheet = currentSheet(); sheet && sheet->path() == path && !block.isEmpty())
        sheet->selectBlock(block.toStdString());
}

QJsonArray Window::breakpointPayload() const
{
    QJsonArray result;
    for (auto it = breakpoints_.cbegin(); it != breakpoints_.cend(); ++it)
        for (auto block = it->cbegin(); block != it->cend(); ++block)
            result.push_back(execution::encodeBreakpoint(it.key(), block.key(), block.value()));
    return result;
}

void Window::loadDebuggerSettings()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("debugger/") + QString::fromLatin1(QByteArray::fromStdString(project_.id).toHex()));
    breakpoints_.clear();
    for (const auto& item : QJsonDocument::fromJson(settings.value("breakpoints").toByteArray()).array()) {
        const auto point = item.toObject();
        const auto document = point["document"].toString();
        const auto block = point["block"].toString();
        if (!document.isEmpty() && !block.isEmpty())
            breakpoints_[document].insert(block, execution::decodeBreakpoint(point));
    }
    refreshBreakpointsPanel();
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
    if (publishingBatch_ || publishedRunner_.state() != QProcess::NotRunning)
        return;
    const auto targets = selectedBuildTargets();
    if (targets.empty())
        return;
    const auto program = compile();
    if (!program)
        return;
    const auto sources = projectSources();
    if (!sources) {
        diagnosticFor("FL201", sources.error());
        return;
    }

    std::vector<std::pair<const PublishTarget*, QString>> destinations;
    const auto* profile = activeBuildProfile();
    if (profile) {
        const auto root = QFileDialog::getExistingDirectory(this, tr("Publish Profile %1").arg(text(profile->name)),
            QFileInfo(projectPath_).absolutePath());
        if (root.isEmpty())
            return;
        const auto executableName = QFileInfo(projectPath_).completeBaseName();
        QStringList existing;
        bool universalQueued = false;
        for (const auto& id : targets) {
            const auto* target = findPublishTarget(id);
            if (!target) {
                diagnosticFor("FL204", tr("Unknown publish target %1.").arg(text(id)));
                continue;
            }
            const bool bundle = publishing::isMacBundle(*target, profile);
            const bool universal = bundle && profile->macBundle.universal;
            if (universal && std::exchange(universalQueued, true))
                continue;
            const auto folder = QDir(root).filePath(universal ? QStringLiteral("macos-universal") : text(target->id));
            if (QFileInfo(folder).isSymLink()) {
                diagnosticFor("FL204", tr("Choose a publish folder without a symbolic link for %1.").arg(text(target->label)));
                continue;
            }
            const auto destination = publishing::destinationFor(*target, QDir(folder).filePath(executableName), bundle);
            if (QFileInfo::exists(destination) && publishing::canPublishTo(destination, projectPath_, sources->paths + sources->assets + sources->testPaths, bundle))
                existing.push_back(QDir(root).relativeFilePath(destination));
            destinations.emplace_back(target, destination);
        }
        if (!existing.isEmpty() && QMessageBox::question(this, tr("Replace Published Files?"),
                tr("Replace these published products?\n\n%1").arg(existing.join(u'\n'))) != QMessageBox::Yes)
            return;
    } else if (const auto* target = findPublishTarget(targets.front())) {
        const bool windows = target->platform == Platform::Windows;
        const auto name = text(project_.name) + (windows ? QStringLiteral(".exe") : QString{});
        const auto filter = windows ? tr("Windows Executables (*.exe)") : tr("All Files (*)");
        const auto filename = QFileDialog::getSaveFileName(this, tr("Publish for %1").arg(text(target->label)),
            QFileInfo(projectPath_).absoluteDir().filePath(name), filter);
        if (filename.isEmpty())
            return;
        destinations.emplace_back(target, publishing::destinationFor(*target, filename));
    }

    publishRequested_ = destinations.size();
    publishSucceeded_ = 0;
    publishedProducts_.clear();
    publishingBatch_ = true;
    updateActions();
    for (const auto& [target, destination] : destinations) {
        const bool bundle = publishing::isMacBundle(*target, profile);
        if (!publishing::canPublishTo(destination, projectPath_, sources->paths + sources->assets + sources->testPaths, bundle)) {
            diagnosticFor("FL204", tr("%1 · Choose a destination outside the project's source files and assets.")
                .arg(text(target->label)));
            continue;
        }
        if (!QDir().mkpath(QFileInfo(destination).absolutePath())) {
            diagnosticFor("FL204", tr("Could not create the destination folder for %1.").arg(text(target->label)));
            continue;
        }
        auto staged = publishing::prepare(*program, *target, destination, {}, &project_, profile);
        if (!staged) {
            diagnosticFor("FL205", tr("%1 · %2").arg(text(target->label), staged.error()));
            continue;
        }
        if (auto assets = publishing::planAssets(*staged, project_, projectPath_); !assets) {
            diagnosticFor("FL205", tr("%1 · %2").arg(text(target->label), assets.error()));
            continue;
        }
        pendingPublications_.push_back(std::make_unique<publishing::StagedPublish>(std::move(*staged)));
    }
    advancePublish();
}

void Window::advancePublish()
{
    if (pendingPublications_.empty()) {
        publishingBatch_ = false;
        showStatus(publishSucceeded_ == publishRequested_ ? tr("Publish succeeded for %1 target(s).").arg(publishSucceeded_) :
            tr("Published %1 of %2 targets. See Problems for details.").arg(publishSucceeded_).arg(publishRequested_));
        updateActions();
        return;
    }
    stagedPublish_ = std::move(pendingPublications_.front());
    pendingPublications_.erase(pendingPublications_.begin());
    showStatus(tr("Linking %1…").arg(stagedPublish_->destination));
    linker_.start(stagedPublish_->driver, stagedPublish_->arguments);
}

void Window::finishPublish(int exitCode, QProcess::ExitStatus status)
{
    if (!stagedPublish_)
        return;
    if (exitCode == 0 && status == QProcess::NormalExit && !stagedPublish_->nextLinks.isEmpty()) {
        const auto command = stagedPublish_->nextLinks.takeFirst();
        QTimer::singleShot(0, this, [this, command] { linker_.start(command.driver, command.arguments); });
        return;
    }
    if (exitCode != 0 || status != QProcess::NormalExit) {
        auto error = QString::fromUtf8(linker_.readAllStandardError()).trimmed();
        if (error.isEmpty())
            error = tr("Linker exited with code %1.").arg(exitCode);
        diagnosticFor("FL207", tr("%1 · %2").arg(stagedPublish_->destination, error));
    } else if (const auto result = publishing::install(*stagedPublish_); !result) {
        diagnosticFor("FL208", tr("%1 · %2").arg(stagedPublish_->destination, result.error()));
    } else {
        ++publishSucceeded_;
        publishedProducts_.append({stagedPublish_->destination, stagedPublish_->targetId,
            publishing::publishedExecutable(*stagedPublish_), stagedPublish_->runnableOnHost,
            std::move(stagedPublish_->packReport)});
        outputDock_->show();
        outputDock_->raise();
        writeOutput(tr("Published %1\n").arg(stagedPublish_->destination));
        if (const auto& pack = publishedProducts_.last().pack)
            writeOutput(tr("Packed %1 assets: %2 → %3 bytes\n")
                .arg(pack->files).arg(pack->unpackedBytes).arg(pack->packedBytes));
    }
    stagedPublish_.reset();
    if (pendingPublications_.empty())
        advancePublish();
    else
        QTimer::singleShot(0, this, &Window::advancePublish);
}

bool Window::dataDiagnostic(QListWidgetItem& item, const QString& message) const
{
    for (const auto& entry : project_.dataFiles) {
        const auto path = sheetPath(entry);
        const auto prefix = path + ". ";
        if (!message.startsWith(prefix))
            continue;
        const auto [table, row] = dataProblemLocation(QStringView(message).sliced(prefix.size()));
        item.setData(Qt::UserRole + 2, path);
        item.setData(Qt::UserRole + 3, table);
        item.setData(Qt::UserRole + 4, row);
        item.setToolTip(tr("Open data file at the reported problem"));
        return true;
    }
    for (const auto& entry : project_.uiFiles) {
        const auto path = sheetPath(entry);
        const auto prefix = path + ". ";
        if (!message.startsWith(prefix))
            continue;
        item.setData(Qt::UserRole + 2, path);
        item.setData(Qt::UserRole + 3, message.mid(prefix.size()).section(QStringLiteral(" · "), 0, 0));
        item.setToolTip(tr("Open the UI Designer at the reported template"));
        return true;
    }
    return false;
}

void Window::showDiagnostic(const Diagnostic& error)
{
    const auto message = localizeDiagnostic(text(error.message));
    auto item = std::make_unique<QListWidgetItem>(tr("%1  %2").arg(text(error.code), message));
    item->setToolTip(QStringLiteral("<qt>%1</qt>").arg(message.toHtmlEscaped().replace('\n', "<br>")));
    item->setData(Qt::UserRole, text(error.location.documentId));
    item->setData(Qt::UserRole + 1, text(error.location.blockId));
    if (error.expression)
        item->setData(Qt::UserRole + 5, text(*error.expression));
    if (error.argument)
        item->setData(Qt::UserRole + 6, int(*error.argument));
    dataDiagnostic(*item, text(error.message));
    auto group = item->data(Qt::UserRole + 2).toString();
    if (group.isEmpty() && !error.location.documentId.empty()) {
        if (const auto sources = projectSources(nullptr, {}, nullptr, true)) {
            const auto document = std::ranges::find(sources->documents, error.location.documentId, &Document::id);
            if (document != sources->documents.end())
                group = sources->paths.at(document - sources->documents.begin());
        }
    }
    item->setData(Qt::UserRole + 7, group);
    if (!group.isEmpty())
        item->setText(tr("%1 · %2").arg(QFileInfo(group).fileName(), item->text()));
    int row = problems_->count();
    for (int index = 0; index < problems_->count(); ++index)
        if (problems_->item(index)->data(Qt::UserRole + 7).toString().localeAwareCompare(group) > 0) {
            row = index;
            break;
        }
    problems_->insertItem(row, item.release());
    problemsDock_->show();
    problemsDock_->raise();
    showStatus(message);
}

void Window::focusDiagnostic(const QListWidgetItem& item)
{
    const auto document = item.data(Qt::UserRole).toString();
    const auto block = item.data(Qt::UserRole + 1).toString();
    const auto path = item.data(Qt::UserRole + 7).toString();
    if (path.isEmpty())
        showSource(document, block);
    else
        navigateTo(path, block);
    const auto* sheet = currentSheet();
    if (!sheet || text(sheet->document().id) != document || text(sheet->selectedId()) != block)
        return;

    QLineEdit* edit = nullptr;
    const auto argument = item.data(Qt::UserRole + 6);
    auto index = argument.isValid() ? argument.toInt() : -1;
    if (index >= 0 && std::size_t(index) < argumentSourceSlots_.size())
        index = int(argumentSourceSlots_[index]);
    if (index >= 0 && std::size_t(index) < argumentEditors_.size())
        edit = argumentEditors_[index]->lineEdit();
    else if (const auto expression = item.data(Qt::UserRole + 5); expression.isValid()) {
        for (auto* field : {value_, right_, step_})
            if (!field->isHidden() && field->text() == expression.toString()) {
                edit = field;
                break;
            }
        if (!edit)
            for (auto* editor : argumentEditors_)
                if (!editor->isHidden() && editor->currentText() == expression.toString()) {
                    edit = editor->lineEdit();
                    break;
                }
    }
    if (edit) {
        propertiesDock_->show();
        propertiesDock_->raise();
        inspectorGroupTitle_->setChecked(true);
        QTimer::singleShot(0, edit, [this, edit] {
            if (auto* scroll = qobject_cast<QScrollArea*>(propertiesDock_->widget()))
                scroll->ensureWidgetVisible(edit);
            edit->setFocus(Qt::OtherFocusReason);
            edit->selectAll();
        });
    }
}

void Window::diagnosticFor(const QString& code, const QString& message)
{
    showDiagnostic({code.toStdString(), message.toStdString(), {}});
}

void Window::writeOutput(const QString& text)
{
    if (!text.isEmpty()) {
        if (activeTest_) {
            auto& log = testResults_[{activeTest_->document, activeTest_->block}].log;
            if (log.size() < 256 * 1024) {
                log.append(text.first(std::min<qsizetype>(text.size(), 256 * 1024 - log.size())));
                if (log.size() == 256 * 1024)
                    log.append(tr("\n… Test output truncated.\n"));
            }
        }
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
    if (publishingBatch_) {
        showStatus(tr("Publishing is in progress."));
        event->ignore();
        return;
    }
    if (!confirmSave()) {
        event->ignore();
        return;
    }
    saveWorkspace(false);
    workspaceTimer_.stop();
    pendingTests_.clear();
    if (runner_.state() != QProcess::NotRunning) {
        runner_.kill();
        runner_.waitForFinished(1000);
    }
    if (publishedRunner_.state() != QProcess::NotRunning) {
        publishedRunner_.terminate();
        if (!publishedRunner_.waitForFinished(500)) {
            publishedRunner_.kill();
            publishedRunner_.waitForFinished(500);
        }
    }
    QSettings preferences;
    if (rememberLayout_) {
        preferences.setValue("window/layout", editorLayout_.isEmpty() ? saveState() : editorLayout_);
        preferences.setValue("window/layoutVersion", 3);
    } else {
        preferences.remove("window/layout");
        preferences.remove("window/layoutVersion");
    }
    preferences.setValue("window/geometry", saveGeometry());
    event->accept();
}

} // namespace flow::studio
