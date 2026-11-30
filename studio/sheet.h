#pragma once

#include "studio/catalog.h"
#include "studio/expressionedit.h"
#include "studio/theme.h"

#include <QUndoStack>
#include <QSet>
#include <QWidget>

#include <functional>

class QMenu;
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
    bool dropLibrary(QStringView token, std::string_view target, Placement placement, bool preview);

    const QString& path() const { return path_; }
    const Document& document() const { return document_; }
    QUndoStack& history() { return history_; }
    const Block* selectedBlock() const;
    std::string selectedId() const;
    const Block* selectedContainer() const;
    bool dropBlock(std::string_view source, std::string_view target, Placement placement);
    void selectBlock(std::string_view id);
    void setTheme(Theme theme);
    void setBreakpoints(QSet<QString> blocks);
    void setExecutionBlock(QString block);
    void setEditingLocked(bool locked);
    bool canBreakAt(std::string_view block) const;
    void toggleBreakpoint(const QString& block);
    void setInlineChoices(QStringList choices, std::vector<CallChoices> callChoices);
    void addBlock(BlockContent content);
    void addCondition();
    void editBlock(BlockContent content);
    void setExported(bool exported);
    void editDetails(bool enabled, bool inverted, std::string description, std::string notes);
    void addModuleImport(std::string path);
    void removeBlock();
    void copyBlocks() const;
    void cutBlocks();
    void pasteBlocks();
    void duplicateBlocks();
    void moveBlock(int delta);
    bool save();

signals:
    void blockSelected();
    void editRequested();
    void libraryInserted();
    void breakpointChanged(const QString& block, bool enabled);
    void populateCallActions(QMenu& menu, QMenu& standard);
    void message(const QString& text);

private:
    friend class SheetEdit;

    void showContextMenu(const QPoint& position);
    void addActionMenu(QMenu& menu);
    void refresh(std::string_view selection);
    void change(Document after, std::string selection, const QString& description);
    void change(Document after, std::vector<std::string> selection, const QString& description);
    std::vector<std::string> selectedIds() const;
    void restoreSelection(const std::vector<std::string>& ids);
    void updateDebugMarkers();

    QString path_;
    Document document_;
    Theme theme_;
    QTreeWidget* tree_;
    QUndoStack history_;
    LibraryFactory libraryFactory_;
    QStringList inlineChoices_;
    std::vector<CallChoices> inlineCalls_;
    QSet<QString> breakpoints_;
    QString executionBlock_;
    bool editingLocked_ = false;
};

} // namespace flow::studio
