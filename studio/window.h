#pragma once

#include "compiler/analysis.h"
#include "document/storage.h"
#include "execution/testing.h"
#include "execution/assetpack.h"
#include "execution/debugexpression.h"
#include "studio/theme.h"
#include "studio/catalog.h"
#include "studio/expressionedit.h"

#include <QMainWindow>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QProcess>
#include <QStringDecoder>
#include <QUndoGroup>
#include <QTimer>

#include <future>
#include <memory>
#include <optional>

class QAction;
class QCheckBox;
class QComboBox;
class QDockWidget;
class QFormLayout;
class QLabel;
class QLineEdit;
class QLockFile;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QMenu;
class QTabWidget;
class QStackedWidget;
class QTemporaryDir;
class QTreeWidget;
class QTreeWidgetItem;
class QToolButton;

namespace flow { struct PublishTarget; }
namespace flow::publishing { struct StagedPublish; }

namespace flow::studio {

class Sheet;
class DebuggerPanel;
class ProfilerPanel;

class Window final : public QMainWindow {
    Q_OBJECT

public:
    explicit Window(QWidget* parent = nullptr);
    ~Window() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildDocks();
    QWidget* buildSceneInspector();
    void showSceneInspection(const QJsonObject& event);
    void sendSceneOverlays();
    void openInspectedActor();
    void updateDockHeaders();
    void sizeDefaultDocks();
    void buildActions();
    void buildProperties(QWidget* panel);
    QAction* addExpressionButton(ExpressionEdit& editor, QToolButton* button = nullptr);
    void updateActions();
    void updateProperties();
    void scheduleDiagnostics();
    void startDiagnostics();
    void updateDiagnosticDisplay();
    void refreshLibrary();
    void insertLibrarySelection();
    std::optional<LibraryEntry> libraryEntry(const Sheet& sheet, QStringView token, std::string_view destination,
                                             bool configure);
    void focusInsertedBlock();
    void updateInvocation(const Invoke* call, const RunScenes* run, const GoToScene* go);
    void editSelectedDefinition();
    bool renameScene(Sheet& sheet, const Block& scene, const QString& name);
    void openScene(const QString& name);
    void findSceneReferences(const QString& name);
    void runFromScene(const QString& path, const QString& block);
    void commitProperties();
    void changeTheme(Theme theme);
    void settings();
    void applyEditorPreferences();
    void setInspectorLayout(bool sideBySide);
    void resetLayout();

    void newProject();
    void newGameProject();
    void openProject();
    bool openProjectPath(const QString& path);
    void useProject(QString path, Project project);
    void buildWelcome();
    void showWelcome();
    void showEditor();
    void refreshRecentProjects();
    void rememberProject();
    void newSheet(SheetKind kind);
    void importModule(bool dependency = false);
    void manageDependencies();
    void importNativeHeader();
    bool addProjectImport(const QString& path);
    void registerAsset();
    void addRegisteredAsset(const QString& path, const QString& folder = {});
    void openPixelArt(const QString& source = {});
    void newUiLayout();
    void registerUiLayout();
    bool addProjectUi(const QString& path);
    void openUiLayout(const QString& path, const QString& selectedTemplate = {});
    void newData();
    void registerData();
    bool addProjectData(const QString& path);
    void openData(const QString& path, const QString& table = {}, int row = -1);
    QStringList projectSceneNames() const;
    bool dataDiagnostic(QListWidgetItem& item, const QString& message) const;
    void previewAsset(const QString& path);
    void browseAssets();
    void findAssetUses(const QString& relative);
    AssetKind assetKindFor(const QString& path) const;
    QStringList registeredAssets() const;
    QStringList assetChoices(std::string_view target, const Parameter& parameter) const;
    QStringList sceneSpawnChoices(std::string_view scene) const;
    void goToDefinition();
    bool dataDefinition(const Block& block, bool navigate);
    void refactorSelection(Sheet& sheet, const QString& block, const QString& field, bool rename, bool binding = false);
    void searchProject();
    void navigateTo(const QString& path, const QString& block);
    void navigateBack();
    void extractFunction();
    void focusDiagnostic(const QListWidgetItem& item);
    void editConstruction();
    void editCallTypeArguments();
    const ResolvedCall* selectedCall() const;
    void openSheet(const QString& path, const QJsonObject& recovery = {});
    void closeSheet(int index);
    bool confirmSave(Sheet* only = nullptr);
    bool saveAll();
    void updateExplorer();
    void showExplorerMenu(const QPoint& position);
    void organizeExplorerFile(const QString& entry, const QString& category, const QString& folder);
    void newExplorerFolder(const QString& category, const QString& parent);
    void populateAddMenu(QMenu& menu);
    void showProjectFile();
    enum class ExplorerFile { Sheet, Module, Asset, Data, Ui };
    enum class ExplorerEdit { Rename, Move, Unregister, Trash };
    void changeExplorerFile(const QString& path, const std::string& entry, ExplorerFile kind, ExplorerEdit operation);
    bool relocateProjectFile(const QString& path, const QString& destination, Project updated, bool asset);
    void restoreWorkspace();
    void saveWorkspace(bool includeOpenEdits = true);
    void checkWorkspace();
    void rememberRecoveryDiscard(const QString& path);
    Sheet* currentSheet() const;
    Sheet* sheetAt(int index) const;
    Sheet* openTab(const QString& path) const;
    QString sheetPath(const std::string& name) const;

    std::expected<std::vector<Document>, QString> sourceDocuments() const;
    std::expected<storage::Sources, QString> projectSources(const Project* project = nullptr,
        const QString& draftPath = {}, const Document* draft = nullptr, bool includeTests = false) const;
    std::optional<Program> compile();
    const Project::BuildProfile* activeBuildProfile() const;
    std::vector<std::string> selectedBuildTargets() const;
    bool hostRunEnabled() const;
    QString buildTargetPreference() const;
    void refreshBuildTargets(const QString& selection = {});
    QString rendererSupportText(const PublishTarget& target, bool macBundle = false) const;
    void refreshBuildTargetSupport();
    void editBuildProfiles();
    void build();
    void run();
    void startRun(bool debugging, bool profiling = false, const RunScenes* preview = nullptr, bool temporarySaves = false,
                  bool honorBreakpoints = false, bool breakOnEntry = false);
    QWidget* buildTestExplorer();
    void setupTestMenu(QMenu& menu);
    void refreshTests();
    void updateTestActions();
    void runTests(bool all, bool debugging = false);
    void advanceTests();
    void finishTest(bool passed, const QString& message = {});
    void updateTestDetails();
    void debuggerCommand(const QString& command);
    void readRunnerMessages(bool final = false);
    void replyConsoleInput(bool eof);
    void resetDebugger(const QString& status);
    void setDebugEditingLock(bool locked);
    void showSource(const QString& document, const QString& block);
    void loadDebuggerSettings();
    void saveDebuggerSettings() const;
    QJsonArray breakpointPayload() const;
    QWidget* buildBreakpointsPanel();
    void refreshBreakpointsPanel();
    void syncSheetBreakpoints(Sheet& sheet);
    void breakpointsChanged();
    void editBreakpoint(const QString& document, const QString& block);
    void publish();
    void advancePublish();
    void finishPublish(int exitCode, QProcess::ExitStatus status);
    void showPublishReport();
    void runPublishedBuild();
    void launchPublished(const QString& executable, const QString& product);
    void showDiagnostic(const Diagnostic& error);
    void diagnosticFor(const QString& code, const QString& message);
    void writeOutput(const QString& text);
    void showStatus(const QString& text);

    Theme theme_ = Theme::Dark;
    std::vector<std::pair<QString, QString>> navigationHistory_;
    EditorPreferences editorPreferences_;
    ArgumentHints argumentHints_ = ArgumentHints::Multiple;
    bool rememberLayout_ = true;
    bool followDebugger_ = true;
    QAction* pinWatchAction_ = nullptr;
    Project project_;
    QString projectPath_;
    QTimer workspaceTimer_;
    std::unique_ptr<QLockFile> workspaceLock_;
    QString workspaceFile_;
    QJsonObject pendingRecovery_;
    QByteArray savedWorkspace_;
    QHash<QString, QByteArray> alertedDiskRevisions_;
    QByteArray originalLayout_;
    QByteArray editorLayout_;
    QStackedWidget* workspace_ = nullptr;
    QWidget* welcome_ = nullptr;
    QListWidget* recentProjects_ = nullptr;
    QPushButton* returnToProject_ = nullptr;
    QUndoGroup histories_;

    QTabWidget* tabs_ = nullptr;
    QTreeWidget* explorer_ = nullptr;
    QTreeWidget* library_ = nullptr;
    QLineEdit* librarySearch_ = nullptr;
    QTreeWidgetItem* projectCalls_ = nullptr;
    QTreeWidgetItem* libraryDivider_ = nullptr;
    QHash<QString, QTreeWidgetItem*> libraryGroups_;
    QPushButton* insertBlock_ = nullptr;
    SheetSymbols symbols_;
    std::vector<Callable> calls_;
    QDockWidget* explorerDock_ = nullptr;
    QDockWidget* libraryDock_ = nullptr;
    QDockWidget* propertiesDock_ = nullptr;
    QDockWidget* outputDock_ = nullptr;
    QDockWidget* problemsDock_ = nullptr;
    QDockWidget* debuggerDock_ = nullptr;
    QDockWidget* sceneInspectorDock_ = nullptr;
    QTreeWidget* sceneInspectionTree_ = nullptr;
    QLabel* sceneInspectionStatus_ = nullptr;
    QHash<QString, QCheckBox*> sceneOverlays_;
    QDockWidget* watchesDock_ = nullptr;
    QDockWidget* profilerDock_ = nullptr;
    ProfilerPanel* profiler_ = nullptr;
    DebuggerPanel* debugger_ = nullptr;
    QPlainTextEdit* output_ = nullptr;
    QWidget* consoleInputRow_ = nullptr;
    QLineEdit* consoleInput_ = nullptr;
    QListWidget* problems_ = nullptr;
    QFormLayout* properties_ = nullptr;
    QLabel* brand_ = nullptr;
    QLabel* statusText_ = nullptr;
    QLabel* selectionText_ = nullptr;
    QLabel* inspectorIcon_ = nullptr;
    QLabel* liveDiagnosticText_ = nullptr;
    QLabel* expectedType_ = nullptr;
    QLabel* inspectorMeta_ = nullptr;
    QWidget* inspectorFields_ = nullptr;
    QToolButton* inspectorGroupTitle_ = nullptr;
    QLabel* kind_ = nullptr;
    QLabel* id_ = nullptr;
    QLineEdit* name_ = nullptr;
    QCheckBox* declareCallResult_ = nullptr;
    QCheckBox* namedCallArguments_ = nullptr;
    QComboBox* casePattern_ = nullptr;
    QComboBox* sceneTarget_ = nullptr;
    QCheckBox* repeatSceneTimer_ = nullptr;
    QLabel* sceneParameterType_ = nullptr;
    QLabel* sceneParameterDefault_ = nullptr;
    bool updatingProperties_ = false;
    QCheckBox* constant_ = nullptr;
    QComboBox* type_ = nullptr;
    QComboBox* operation_ = nullptr;
    QLineEdit* right_ = nullptr;
    QLineEdit* step_ = nullptr;
    QLabel* valueLabel_ = nullptr;
    QLineEdit* value_ = nullptr;
    QAction* valueExpression_ = nullptr;
    QAction* rightExpression_ = nullptr;
    QComboBox* callTarget_ = nullptr;
    QComboBox* publishTarget_ = nullptr;
    QToolButton* buildProfilesButton_ = nullptr;
    QWidget* argumentPanel_ = nullptr;
    QFormLayout* arguments_ = nullptr;
    std::vector<QComboBox*> argumentEditors_;
    std::vector<std::size_t> argumentSourceSlots_;
    std::string argumentTarget_;
    std::vector<Parameter> argumentParameters_;
    std::vector<CallChoices> argumentCompletions_;
    QLabel* resolvedSignature_ = nullptr;
    QPushButton* typeArguments_ = nullptr;
    QPushButton* definition_ = nullptr;
    QPushButton* construct_ = nullptr;
    QPushButton* goToDefinition_ = nullptr;
    QCheckBox* exported_ = nullptr;
    QWidget* blockBehavior_ = nullptr;
    QWidget* blockDetails_ = nullptr;
    QCheckBox* blockEnabled_ = nullptr;
    QCheckBox* blockInverted_ = nullptr;
    QLineEdit* blockDescription_ = nullptr;
    QLineEdit* blockNotes_ = nullptr;
    QComboBox* blockAccent_ = nullptr;
    QComboBox* blockBadge_ = nullptr;
    QMenu* projectAddMenu_ = nullptr;
    QAction* projectFileAction_ = nullptr;
    QAction* newSceneAction_ = nullptr;
    QAction* registerAssetAction_ = nullptr;
    QAction* browseAssetsAction_ = nullptr;
    QAction* newPixelArtAction_ = nullptr;
    QAction* newSheetAction_ = nullptr;
    QAction* newFunctionAction_ = nullptr;
    QAction* newTestAction_ = nullptr;
    QAction* newTypesAction_ = nullptr;
    QAction* newModuleAction_ = nullptr;
    QAction* importModuleAction_ = nullptr;
    QAction* dependenciesAction_ = nullptr;
    QAction* nativeHeaderAction_ = nullptr;
    QAction* newDataAction_ = nullptr;
    QAction* newUiAction_ = nullptr;
    QAction* registerUiAction_ = nullptr;
    QAction* registerDataAction_ = nullptr;
    QAction* dependencyAction_ = nullptr;
    QAction* saveAction_ = nullptr;
    QAction* saveAllAction_ = nullptr;
    QAction* deleteAction_ = nullptr;
    QAction* moveUpAction_ = nullptr;
    QAction* moveDownAction_ = nullptr;
    QAction* runAction_ = nullptr;
    QAction* runWithoutDebuggingAction_ = nullptr;
    QAction* buildAction_ = nullptr;
    QAction* publishAction_ = nullptr;
    QAction* publishReportAction_ = nullptr;
    QAction* runPublishedAction_ = nullptr;
    QAction* stopPublishedAction_ = nullptr;
    QAction* stopAction_ = nullptr;
    QAction* debugAction_ = nullptr;
    QAction* debugFromStartAction_ = nullptr;
    QAction* profileAction_ = nullptr;
    QAction* breakpointAction_ = nullptr;
    QAction* editBreakpointAction_ = nullptr;
    QDockWidget* breakpointsDock_ = nullptr;
    QTreeWidget* breakpointsTree_ = nullptr;
    QAction* pauseAction_ = nullptr;
    QAction* continueAction_ = nullptr;
    QAction* stepIntoAction_ = nullptr;
    QAction* stepOverAction_ = nullptr;
    QAction* stepOutAction_ = nullptr;

    QTimer diagnosticTimer_;
    QTimer diagnosticPoll_;
    struct LiveAnalysis {
        std::optional<Diagnostic> error;
        std::vector<ResolvedCall> calls;
        ExpressionArgumentHints expressionHints;
    };
    std::future<LiveAnalysis> diagnosticWork_;
    std::vector<ResolvedCall> resolvedCalls_;
    std::optional<Diagnostic> liveDiagnostic_;
    std::uint64_t diagnosticGeneration_ = 0;
    std::uint64_t runningDiagnosticGeneration_ = 0;

    struct TestResult {
        QString status;
        QString duration;
        QString log;
        QJsonObject failure;
    };
    QDockWidget* testDock_ = nullptr;
    QTreeWidget* testTree_ = nullptr;
    QPlainTextEdit* testDetails_ = nullptr;
    QAction* runAllTests_ = nullptr;
    QAction* runSelectedTest_ = nullptr;
    QAction* debugSelectedTest_ = nullptr;
    QAction* openTestSource_ = nullptr;
    std::vector<testing::Case> tests_;
    std::vector<testing::Case> pendingTests_;
    std::optional<testing::Case> activeTest_;
    std::optional<storage::Sources> testSources_;
    QHash<QPair<QString, QString>, TestResult> testResults_;
    std::unique_ptr<QTemporaryDir> testScratch_;
    QElapsedTimer testElapsed_;
    QTimer testTimeout_;
    bool debugTest_ = false;
    QString testStopReason_;

    std::unique_ptr<QTemporaryDir> previewScratch_;
    QProcess runner_;
    QByteArray runPayload_;
    QByteArray runnerMessages_;
    bool debugging_ = false;
    bool debugPaused_ = false;
    bool pauseRequested_ = false;
    int debugDepth_ = 0;
    QHash<QString, QHash<QString, execution::BreakpointRule>> breakpoints_;
    QHash<QString, QString> debugFiles_;
    QHash<QString, QString> debugPaths_;
    QStringDecoder outputDecoder_{QStringDecoder::Utf8};
    QProcess linker_;
    struct PublishedProduct {
        QString destination;
        QString target;
        QString executable;
        bool host = false;
        std::optional<publishing::PackReport> pack;
    };
    QList<PublishedProduct> publishedProducts_;
    QProcess publishedRunner_;
    QStringDecoder publishedOutputDecoder_{QStringDecoder::Utf8};
    std::unique_ptr<publishing::StagedPublish> stagedPublish_;
    std::vector<std::unique_ptr<publishing::StagedPublish>> pendingPublications_;
    std::size_t publishRequested_ = 0;
    std::size_t publishSucceeded_ = 0;
    bool publishingBatch_ = false;
};

} // namespace flow::studio
