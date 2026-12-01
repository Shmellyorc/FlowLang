#pragma once

#include "compiler/analysis.h"
#include "studio/catalog.h"
#include "studio/expressionedit.h"
#include "studio/theme.h"

#include <QUndoStack>
#include <QSet>
#include <QWidget>

#include <functional>
#include <memory>

class QMenu;
class QAction;
class QIcon;
class QTreeWidget;
class QTreeWidgetItem;

namespace flow::studio {

class SheetEdit;

class Sheet final : public QWidget {
    Q_OBJECT

public:
    using LibraryFactory = std::function<std::optional<LibraryEntry>(QStringView, std::string_view, bool)>;

    Sheet(QString path, Document document, Theme theme, QWidget* parent = nullptr);
    void setLibraryFactory(LibraryFactory factory) { libraryFactory_ = std::move(factory); }
    void insertLibrary(QStringView token);
    QAction* addLibraryAction(QMenu& menu, const QIcon& glyph, const QString& title, const QString& token);
    bool dropLibrary(QStringView token, std::string_view target, Placement placement, bool preview);

    const QString& path() const { return path_; }
    void loadRefactoredDocument(Document document);
    void setPath(QString path);
    static QByteArray fileRevision(const QString& path);
    const QByteArray& diskRevision() const { return diskRevision_; }
    void restoreRecovery(Document document, QByteArray revision);
    QPoint scrollPosition() const;
    void restoreView(std::string_view block, QPoint scroll);
    bool reloadFromDisk();
    bool resolveDiskChange();
    const Document& document() const { return document_; }
    QUndoStack& history() { return history_; }
    const Block* selectedBlock() const;
    const Parameter* selectedSceneParameter(std::string* owner = nullptr) const;
    std::string selectedId() const;
    const Block* selectedContainer() const;
    bool dropBlock(std::string_view source, std::string_view target, Placement placement);
    void selectBlock(std::string_view id);
    std::vector<std::string> selectedIds() const;
    void applyExtraction(Document document, std::string selection);
    void setTheme(Theme theme);
    void setEditorPreferences(EditorPreferences preferences);
    void setBreakpoints(QSet<QString> blocks, QSet<QString> disabled = {}, QSet<QString> logpoints = {});
    void setExecutionBlock(QString block, bool breakpoint = false);
    void setLiveDiagnostic(const QString& block, const QString& message, const QVariant& expression = {});
    void setEditingLocked(bool locked);
    bool canBreakAt(std::string_view block) const;
    void toggleBreakpoint(const QString& block);
    void setInlineChoices(QStringList choices, std::vector<CallChoices> callChoices);
    void setCallSignatures(std::span<const ResolvedCall> calls,
        std::shared_ptr<const ExpressionArgumentHints> expressionHints);
    void setArgumentHints(ArgumentHints hints);
    void addBlock(BlockContent content);
    void addCondition();
    void editBlock(BlockContent content);
    void setExported(bool exported);
    void editDetails(bool enabled, bool inverted, std::string description, std::string notes,
                     std::string accent = {}, std::string badge = {});
    void addModuleImport(std::string path);
    void removeBlock();
    void copyBlocks() const;
    void cutBlocks();
    void pasteBlocks();
    void duplicateBlocks();
    void moveBlock(int delta);
    bool save();

protected:
    void showEvent(QShowEvent* event) override;

signals:
    void blockSelected();
    void documentChanged();
    void editRequested();
    void sceneParametersRequested();
    void openSceneRequested(const QString& target);
    void sceneReferencesRequested(const QString& name);
    void symbolRefactorRequested(QString block, QString field, bool rename);
    void bindingRefactorRequested(QString block, QString parameter, bool rename);
    void extractRequested();
    void libraryInserted(const QString& token);
    void breakpointChanged(const QString& block, bool enabled);
    void breakpointEditRequested(const QString& block);
    void populateCallActions(QMenu& libraries, QMenu& standard, QMenu& more);
    void message(const QString& text);

private:
    friend class SheetEdit;
    bool saveCurrentDocument();
    void applyRestoredScroll();
    void refreshCallLabels();

    void showContextMenu(const QPoint& position);
    void addActionMenu(QMenu& menu);
    void refresh(std::string_view selection);
    void change(Document after, std::string selection, const QString& description);
    void change(Document after, std::vector<std::string> selection, const QString& description);
    void restoreSelection(const std::vector<std::string>& ids);
    void updateDebugMarkers();

    QString path_;
    QByteArray diskRevision_;
    std::optional<QPoint> pendingScroll_;
    Document document_;
    Theme theme_;
    EditorPreferences editorPreferences_;
    QTreeWidget* tree_;
    QUndoStack history_;
    LibraryFactory libraryFactory_;
    QStringList inlineChoices_;
    std::vector<CallChoices> inlineCalls_;
    QSet<QString> breakpoints_;
    QSet<QString> mutedBreakpoints_;
    QSet<QString> logpoints_;
    QString executionBlock_;
    QHash<QString, QStringList> callParameters_;
    ArgumentHints argumentHints_ = ArgumentHints::Multiple;
    std::shared_ptr<const ExpressionArgumentHints> expressionHints_;
    bool executionBreakpoint_ = false;
    bool editingLocked_ = false;
};

} // namespace flow::studio
