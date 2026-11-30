#pragma once

#include "compiler/analysis.h"
#include "document/storage.h"
#include "studio/theme.h"
#include "studio/catalog.h"
#include "studio/expressionedit.h"

#include <QMainWindow>
#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QProcess>
#include <QStringDecoder>
#include <QUndoGroup>

#include <memory>
#include <optional>

class QAction;
class QCheckBox;
class QComboBox;
class QDockWidget;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTemporaryDir;
class QTreeWidget;
class QTreeWidgetItem;

namespace flow::publishing { struct StagedPublish; }

namespace flow::studio {

class Sheet;
class DebuggerPanel;

class Window final : public QMainWindow {
    Q_OBJECT

public:
    explicit Window(QWidget* parent = nullptr);
    ~Window() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildDocks();
    void updateDockHeaders();
    void sizeDefaultDocks();
    void buildActions();
    void buildProperties(QWidget* panel);
    void updateActions();
    void updateProperties();
    void refreshLibrary();
    void insertLibrarySelection();
    std::optional<LibraryEntry> libraryEntry(const Sheet& sheet, QStringView token, std::string_view destination,
                                             bool configure);
    void focusInsertedBlock();
    void updateInvocation(const Invoke* call);
    void editSelectedDefinition();
    void commitProperties();
    void changeTheme(Theme theme);
    void settings();
    void resetLayout();

    void newProject();
    void openProject();
    void useProject(QString path, Project project);
    void newSheet(SheetKind kind);
    void importModule(bool dependency = false);
    bool addProjectImport(const QString& path);
    void registerAsset();
    void previewAsset(const QString& path);
    void goToDefinition();
    void openSheet(const QString& path);
    void closeSheet(int index);
    bool confirmSave(Sheet* only = nullptr);
    bool saveAll();
    void updateExplorer();
    Sheet* currentSheet() const;
    Sheet* sheetAt(int index) const;
    Sheet* openTab(const QString& path) const;
    QString sheetPath(const std::string& name) const;

    std::expected<std::vector<Document>, QString> sourceDocuments() const;
    std::expected<storage::Sources, QString> projectSources(const Project* project = nullptr,
        const QString& draftPath = {}, const Document* draft = nullptr) const;
    std::optional<Program> compile();
    void build();
    void run();
    void startRun(bool debugging, bool profiling = false);
    void debuggerCommand(const QString& command);
    void readRunnerMessages(bool final = false);
    void replyConsoleInput(bool eof);
    void resetDebugger(const QString& status);
    void setDebugEditingLock(bool locked);
    void showSource(const QString& document, const QString& block);
    void loadDebuggerSettings();
    void saveDebuggerSettings() const;
    QJsonArray breakpointPayload() const;
    void publish();
    void finishPublish(int exitCode, QProcess::ExitStatus status);
    void showDiagnostic(const Diagnostic& error);
    void diagnosticFor(const QString& code, const QString& message);
    void writeOutput(const QString& text);
    void showStatus(const QString& text);

    Theme theme_ = Theme::Dark;
    Project project_;
    QString projectPath_;
    QByteArray originalLayout_;
    QUndoGroup histories_;

    QTabWidget* tabs_ = nullptr;
    QTreeWidget* explorer_ = nullptr;
    QTreeWidget* library_ = nullptr;
    QLineEdit* librarySearch_ = nullptr;
    QTreeWidgetItem* projectCalls_ = nullptr;
    QPushButton* insertBlock_ = nullptr;
    SheetSymbols symbols_;
    std::vector<Callable> calls_;
    QDockWidget* explorerDock_ = nullptr;
    QDockWidget* propertiesDock_ = nullptr;
    QDockWidget* outputDock_ = nullptr;
    QDockWidget* problemsDock_ = nullptr;
    QDockWidget* debuggerDock_ = nullptr;
    QDockWidget* watchesDock_ = nullptr;
    QDockWidget* profilerDock_ = nullptr;
    QTreeWidget* profileResults_ = nullptr;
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
    QLabel* inspectorMeta_ = nullptr;
    QWidget* inspectorFields_ = nullptr;
    QLabel* inspectorGroupTitle_ = nullptr;
    QLabel* kind_ = nullptr;
    QLabel* id_ = nullptr;
    QLineEdit* name_ = nullptr;
    QComboBox* type_ = nullptr;
    QComboBox* operation_ = nullptr;
    QLineEdit* right_ = nullptr;
    QLineEdit* step_ = nullptr;
    QLabel* valueLabel_ = nullptr;
    QLineEdit* value_ = nullptr;
    QComboBox* callTarget_ = nullptr;
    QComboBox* publishTarget_ = nullptr;
    QWidget* argumentPanel_ = nullptr;
    QFormLayout* arguments_ = nullptr;
    std::vector<QComboBox*> argumentEditors_;
    std::string argumentTarget_;
    std::vector<Parameter> argumentParameters_;
    std::vector<CallChoices> argumentCompletions_;
    QPushButton* definition_ = nullptr;
    QPushButton* goToDefinition_ = nullptr;
    QCheckBox* exported_ = nullptr;
    QWidget* blockBehavior_ = nullptr;
    QWidget* blockDetails_ = nullptr;
    QCheckBox* blockEnabled_ = nullptr;
    QCheckBox* blockInverted_ = nullptr;
    QLineEdit* blockDescription_ = nullptr;
    QLineEdit* blockNotes_ = nullptr;
    QAction* newSheetAction_ = nullptr;
    QAction* newTypesAction_ = nullptr;
    QAction* newModuleAction_ = nullptr;
    QAction* importModuleAction_ = nullptr;
    QAction* dependencyAction_ = nullptr;
    QAction* saveAction_ = nullptr;
    QAction* saveAllAction_ = nullptr;
    QAction* deleteAction_ = nullptr;
    QAction* moveUpAction_ = nullptr;
    QAction* moveDownAction_ = nullptr;
    QAction* runAction_ = nullptr;
    QAction* buildAction_ = nullptr;
    QAction* publishAction_ = nullptr;
    QAction* stopAction_ = nullptr;
    QAction* debugAction_ = nullptr;
    QAction* profileAction_ = nullptr;
    QAction* breakpointAction_ = nullptr;
    QAction* pauseAction_ = nullptr;
    QAction* continueAction_ = nullptr;
    QAction* stepIntoAction_ = nullptr;
    QAction* stepOverAction_ = nullptr;
    QAction* stepOutAction_ = nullptr;

    QProcess runner_;
    QByteArray runPayload_;
    QByteArray runnerMessages_;
    bool debugging_ = false;
    bool debugPaused_ = false;
    bool pauseRequested_ = false;
    int debugDepth_ = 0;
    QHash<QString, QSet<QString>> breakpoints_;
    QHash<QString, QString> debugFiles_;
    QHash<QString, QString> debugPaths_;
    QStringDecoder outputDecoder_{QStringDecoder::Utf8};
    QProcess linker_;
    std::unique_ptr<publishing::StagedPublish> stagedPublish_;
};

} // namespace flow::studio
