#include "studio/window.h"
#include "studio/dialog.h"
#include "studio/sheet.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QLockFile>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QShowEvent>
#include <QSplitter>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace flow::studio {
namespace {

QByteArray readBytes(const QString& path)
{
    QFile file(path);
    if (QFileInfo(path).isSymLink() || !file.open(QIODevice::ReadOnly))
        return {};
    auto bytes = file.readAll();
    return file.error() == QFileDevice::NoError ? bytes : QByteArray{};
}

bool projectRelative(const QString& name)
{
    return !name.isEmpty() && name != "." && name != ".." && !name.startsWith("../") &&
        !name.startsWith(".flowlang/") && QDir::isRelativePath(name) && name == QDir::cleanPath(name);
}

QString localSheet(const QDir& root, const QString& relative)
{
    if (!projectRelative(relative) || !sheetKind(relative.toStdString()))
        return {};
    const QFileInfo file(root.filePath(relative));
    const auto parent = file.absoluteDir().canonicalPath();
    return !file.isSymLink() && !parent.isEmpty() &&
        (parent == root.path() || projectRelative(root.relativeFilePath(parent))) ? file.absoluteFilePath() : QString{};
}

} // namespace

QByteArray Sheet::fileRevision(const QString& path)
{
    const auto bytes = readBytes(path);
    if (bytes.isNull())
        return QFileInfo::exists(path) || QFileInfo(path).isSymLink() ? QByteArray("unreadable") : QByteArray{};
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

void Sheet::setPath(QString path)
{
    path_ = std::move(path);
    diskRevision_ = fileRevision(path_);
}

void Sheet::restoreRecovery(Document document, QByteArray revision)
{
    loadRefactoredDocument(std::move(document));
    diskRevision_ = std::move(revision);
    history_.resetClean();
}

QPoint Sheet::scrollPosition() const
{
    return pendingScroll_.value_or(QPoint(tree_->horizontalScrollBar()->value(), tree_->verticalScrollBar()->value()));
}

void Sheet::restoreView(std::string_view block, QPoint scroll)
{
    if (!block.empty())
        selectBlock(block);
    pendingScroll_ = scroll;
    if (isVisible())
        QTimer::singleShot(0, this, &Sheet::applyRestoredScroll);
}

void Sheet::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (pendingScroll_)
        QTimer::singleShot(0, this, &Sheet::applyRestoredScroll);
}

void Sheet::applyRestoredScroll()
{
    if (!isVisible() || !pendingScroll_)
        return;
    tree_->doItemsLayout();
    tree_->verticalScrollBar()->setValue(pendingScroll_->y());
    tree_->horizontalScrollBar()->setValue(pendingScroll_->x());
    pendingScroll_.reset();
}

bool Sheet::reloadFromDisk()
{
    const auto revision = fileRevision(path_);
    if (revision.isEmpty() || revision == "unreadable")
        return false;
    auto updated = storage::readDocument(path_);
    if (!updated || fileRevision(path_) != revision)
        return false;
    const auto scroll = scrollPosition();
    loadRefactoredDocument(std::move(*updated));
    restoreView({}, scroll);
    return true;
}

bool Sheet::resolveDiskChange()
{
    const auto current = fileRevision(path_);
    if (current == diskRevision_) {
        emit message(tr("This sheet matches its last saved revision."));
        return true;
    }
    StudioDialog dialog(this);
    dialog.setObjectName("diskConflictDialog");
    dialog.setWindowTitle(tr("Review Changes on Disk"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* description = new QLabel(tr("%1 changed on disk. Choose which version to keep.").arg(QFileInfo(path_).fileName()), &dialog);
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* comparison = new QSplitter(&dialog);
    const auto pane = [&](const QString& title, const QString& contents, const QString& name) {
        auto* panel = new QWidget(comparison);
        auto* column = new QVBoxLayout(panel);
        column->setContentsMargins(0, 0, 0, 0);
        column->addWidget(new QLabel(title, panel));
        auto* editor = new QPlainTextEdit(contents, panel);
        editor->setObjectName(name);
        editor->setReadOnly(true);
        editor->setLineWrapMode(QPlainTextEdit::NoWrap);
        column->addWidget(editor);
        comparison->addWidget(panel);
    };
    pane(tr("In Studio"), QString::fromUtf8(QJsonDocument(storage::encode(document_)).toJson()), "studioRevision");
    const auto disk = readBytes(path_);
    const auto parsed = QJsonDocument::fromJson(disk);
    const auto diskText = disk.isNull() ? tr("The file is missing or cannot be opened.") :
        QString::fromUtf8(parsed.isNull() ? disk : parsed.toJson());
    pane(tr("On disk"), diskText, "diskRevision");
    layout->addWidget(comparison, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* useDisk = buttons->addButton(tr("Reload from Disk"), QDialogButtonBox::ActionRole);
    auto* useEditor = buttons->addButton(tr("Save Studio Version"), QDialogButtonBox::ActionRole);
    useDisk->setObjectName("reloadDiskVersion");
    useEditor->setObjectName("saveStudioVersion");
    useDisk->setEnabled(!QFileInfo(path_).isSymLink() && storage::decodeDocument(parsed.object()).has_value());
    connect(useDisk, &QPushButton::clicked, &dialog, [&] { dialog.done(2); });
    connect(useEditor, &QPushButton::clicked, &dialog, [&] { dialog.done(3); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(1000, 600);
    const auto choice = dialog.exec();
    if (!choice)
        return false;
    if (fileRevision(path_) != current) {
        emit message(tr("The file changed again. Review the latest disk version before saving."));
        return false;
    }
    return choice == 2 ? reloadFromDisk() : saveCurrentDocument();
}

void Window::rememberRecoveryDiscard(const QString& path)
{
    pendingRecovery_.remove(QFileInfo(projectPath_).absoluteDir().relativeFilePath(path));
    alertedDiskRevisions_.remove(path);
}

void Window::saveWorkspace(bool includeOpenEdits)
{
    if (workspaceFile_.isEmpty())
        return;
    const QDir root(QFileInfo(projectPath_).absolutePath());
    const auto relative = [&](const Sheet& sheet) { return root.relativeFilePath(sheet.path()); };
    QJsonArray tabs;
    auto recovery = pendingRecovery_;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* sheet = sheetAt(i);
        const auto path = relative(*sheet);
        if (localSheet(root, path).isEmpty())
            continue;
        const auto scroll = sheet->scrollPosition();
        tabs.append(QJsonObject{{"path", path}, {"block", QString::fromStdString(sheet->selectedId())},
            {"x", scroll.x()}, {"y", scroll.y()}});
        if (includeOpenEdits && !sheet->history().isClean()) {
            recovery[path] = QJsonObject{{"document", storage::encode(sheet->document())},
                {"revision", QString::fromLatin1(sheet->diskRevision().toHex())}};
        }
    }
    const auto* active = sheetAt(tabs_->currentIndex());
    const QJsonObject workspace{{"version", 1}, {"tabs", tabs}, {"recovery", recovery},
        {"active", active ? relative(*active) : QString{}}};
    const auto encoded = QJsonDocument(workspace).toJson(QJsonDocument::Compact);
    if (encoded != savedWorkspace_) {
        if (const auto saved = storage::writeBytes(workspaceFile_, encoded); saved)
            savedWorkspace_ = encoded;
        else
            showStatus(tr("Could not save workspace recovery. %1").arg(saved.error()));
    }
}

void Window::restoreWorkspace()
{
    const QDir root(QFileInfo(projectPath_).absolutePath());
    const auto stateDir = root.filePath(".flowlang/workspace");
    if (!QFileInfo(root.filePath(".flowlang")).isSymLink() && !QFileInfo(stateDir).isSymLink() && QDir().mkpath(stateDir)) {
        const auto name = QCryptographicHash::hash(QFileInfo(projectPath_).fileName().toUtf8(), QCryptographicHash::Sha256).toHex();
        const auto stateFile = QDir(stateDir).filePath(QString::fromLatin1(name) + ".json");
        auto lock = std::make_unique<QLockFile>(stateFile + ".lock");
        lock->setStaleLockTime(0);
        if (!QFileInfo(stateFile).isSymLink() && lock->tryLock(0)) {
            workspaceFile_ = stateFile;
            workspaceLock_ = std::move(lock);
        }
    }
    savedWorkspace_ = readBytes(workspaceFile_);
    const auto state = QJsonDocument::fromJson(savedWorkspace_).object();
    pendingRecovery_ = state["recovery"].toObject();
    auto candidates = pendingRecovery_.keys();
    candidates.removeIf([&](const QString& path) {
        const auto file = localSheet(root, path);
        const auto draft = storage::decodeDocument(pendingRecovery_[path].toObject()["document"].toObject());
        if (file.isEmpty() || !draft)
            return true;
        const auto disk = storage::readDocument(file);
        if (disk && *disk == *draft) {
            pendingRecovery_.remove(path);
            return true;
        }
        return false;
    });
    QJsonObject chosen;
    if (!candidates.isEmpty()) {
        StudioDialog dialog(this);
        dialog.setObjectName("workspaceRecoveryDialog");
        dialog.setWindowTitle(tr("Recover Unsaved Sheets"));
        auto* layout = new QVBoxLayout(&dialog);
        layout->addWidget(new QLabel(tr("Select the edits you want to restore into Studio."), &dialog));
        auto* list = new QListWidget(&dialog);
        list->setObjectName("recoverableSheets");
        for (const auto& path : candidates) {
            auto* item = new QListWidgetItem(path, list);
            item->setCheckState(Qt::Checked);
        }
        layout->addWidget(list);
        auto* buttons = new QDialogButtonBox(&dialog);
        auto* restore = buttons->addButton(tr("Restore Selected"), QDialogButtonBox::AcceptRole);
        restore->setObjectName("restoreSelectedSheets");
        auto* discard = buttons->addButton(tr("Discard All"), QDialogButtonBox::DestructiveRole);
        buttons->addButton(tr("Later"), QDialogButtonBox::RejectRole);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(discard, &QPushButton::clicked, &dialog, [&] {
            if (QMessageBox::question(&dialog, tr("Discard Recovery Copies"),
                    tr("Permanently discard the unsaved recovery copies?"),
                    QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Discard)
                dialog.done(2);
        });
        layout->addWidget(buttons);
        dialog.resize(530, 320);
        const auto choice = dialog.exec();
        if (choice == QDialog::Accepted) {
            for (int i = 0; i < list->count(); ++i) {
                const auto* item = list->item(i);
                if (item->checkState() == Qt::Checked)
                    chosen[item->text()] = pendingRecovery_[item->text()];
            }
        } else if (choice == 2) {
            pendingRecovery_ = {};
        }
    }

    if (state["version"].toInt() == 1) {
        for (const auto& tab : state["tabs"].toArray()) {
            const auto view = tab.toObject();
            const auto relative = view["path"].toString();
            const auto path = localSheet(root, relative);
            if (path.isEmpty())
                continue;
            openSheet(path, chosen.take(relative).toObject());
            if (auto* sheet = openTab(path)) {
                const auto block = view["block"].toString().toStdString();
                const QPoint scroll(view["x"].toInt(), view["y"].toInt());
                QTimer::singleShot(0, sheet, [sheet, block, scroll] { sheet->restoreView(block, scroll); });
            }
        }
    }
    if (!tabs_->count() && (state["version"].toInt() != 1 || !state["tabs"].toArray().isEmpty()) &&
        !project_.sheets.empty())
        openSheet(sheetPath(project_.sheets.front()));
    for (auto it = chosen.begin(); it != chosen.end(); ++it) {
        const auto path = localSheet(root, it.key());
        if (!path.isEmpty())
            openSheet(path, it->toObject());
    }
    // Restored drafts now live in their tabs and are written again by the next checkpoint.
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto* sheet = sheetAt(i); !sheet->history().isClean())
            pendingRecovery_.remove(root.relativeFilePath(sheet->path()));
    if (auto* active = openTab(localSheet(root, state["active"].toString())))
        tabs_->setCurrentWidget(active);
    saveWorkspace();
    workspaceTimer_.start(1000);
}

void Window::checkWorkspace()
{
    if (projectPath_.isEmpty() || QApplication::activeModalWidget())
        return;
    if (!debugging_ && !publishingBatch_) {
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* sheet = sheetAt(i);
            const auto revision = Sheet::fileRevision(sheet->path());
            const auto title = QFileInfo(sheet->path()).fileName() + (sheet->history().isClean() ? QString{} : "*");
            if (revision == sheet->diskRevision()) {
                alertedDiskRevisions_.remove(sheet->path());
                tabs_->setTabText(i, title);
                tabs_->setTabToolTip(i, sheet->path());
            } else if (sheet->history().isClean() && sheet->reloadFromDisk()) {
                alertedDiskRevisions_.remove(sheet->path());
                syncSheetBreakpoints(*sheet);
                showStatus(tr("Reloaded %1 after a disk change.").arg(QFileInfo(sheet->path()).fileName()));
            } else {
                tabs_->setTabText(i, title + " !");
                tabs_->setTabToolTip(i, tr("Changed on disk. Use File → Review Changes on Disk."));
                if (!alertedDiskRevisions_.contains(sheet->path()) || alertedDiskRevisions_[sheet->path()] != revision) {
                    alertedDiskRevisions_[sheet->path()] = revision;
                    showStatus(tr("%1 changed on disk. Review both versions before saving.").arg(QFileInfo(sheet->path()).fileName()));
                }
            }
        }
    }
    saveWorkspace();
}

} // namespace flow::studio
