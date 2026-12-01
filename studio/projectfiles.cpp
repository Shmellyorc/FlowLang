#include "studio/window.h"
#include "studio/dialog.h"

#include "compiler/refactor.h"
#include "studio/sheet.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QHeaderView>
#include <QTreeWidget>
#include <QLabel>
#include <QMap>
#include <algorithm>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace flow::studio {
namespace {

bool insideProject(QStringView relative)
{
    return !relative.isEmpty() && QDir::isRelativePath(relative.toString()) &&
        !relative.contains(QChar(92)) && !relative.startsWith(u".flowlang/") &&
        !relative.contains(QChar::Null) && !relative.contains(QChar(10)) && !relative.contains(QChar(13)) &&
        std::ranges::none_of(relative.split(u'/'), [](QStringView part) {
            return part.isEmpty() || part == u"." || part == u"..";
        });
}

std::expected<QByteArray, QString> bytesAt(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::unexpected(file.errorString());
    const auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return std::unexpected(file.errorString());
    return bytes;
}

struct Rewrite {
    QByteArray before;
    QByteArray after;
    std::optional<Document> sheet;
};

struct AssetSite {
    QString name;
    QString field;
    int row = -1;
};

QList<AssetSite> rewriteAssetCells(QJsonObject& data, const QString& before, const QString& after)
{
    auto tables = data["tables"].toArray();
    QList<AssetSite> changes;
    for (qsizetype tableIndex = 0; tableIndex < tables.size(); ++tableIndex) {
        auto table = tables[tableIndex].toObject();
        const auto columns = table["columns"].toArray();
        auto rows = table["rows"].toArray();
        for (qsizetype column = 0; column < columns.size(); ++column) {
            if (columns[column].toObject()["type"].toString() != "asset")
                continue;
            for (qsizetype index = 0; index < rows.size(); ++index) {
                auto row = rows[index].toArray();
                if (column < row.size() && QDir::cleanPath(row[column].toString()) == before) {
                    row[column] = after;
                    rows[index] = row;
                    changes.append({table["name"].toString(), columns[column].toObject()["name"].toString(), int(index)});
                }
            }
        }
        table["rows"] = rows;
        tables[tableIndex] = table;
    }
    data["tables"] = tables;
    return changes;
}

QList<AssetSite> rewriteUiAssets(QJsonObject& ui, const QString& before, const QString& after)
{
    QList<AssetSite> sites;
    const auto rewrite = [&](QJsonObject& values, const QString& key, const QString& layout, const QString& field) {
        const auto value = values.value(key);
        if (value.isString() && QDir::cleanPath(value.toString()) == before) {
            sites.append({layout, field});
            values.insert(key, after);
        }
    };
    auto templates = ui["templates"].toArray();
    for (qsizetype i = 0; i < templates.size(); ++i) {
        auto entry = templates[i].toObject();
        const auto name = entry["name"].toString();
        auto inputs = entry.value("inputs").toArray();
        for (qsizetype j = 0; j < inputs.size(); ++j) {
            auto input = inputs[j].toObject();
            if (input["type"] == "string") {
                const auto parameter = input["name"].toString();
                rewrite(input, "default", name, QObject::tr("%1 · default").arg(parameter));
                rewrite(input, "preview", name, QObject::tr("%1 · preview").arg(parameter));
            }
            inputs[j] = input;
        }
        if (entry.contains("inputs"))
            entry["inputs"] = inputs;
        const auto walk = [&](const auto& self, QJsonObject node, int depth) -> QJsonObject {
            if (depth >= 32)
                return node;
            if (node.value("kind") == "Component" && node.value("arguments").isObject()) {
                auto args = node.value("arguments").toObject();
                for (const auto& key : args.keys())
                    rewrite(args, key, name, node["id"].toString() + " · " + key);
                node["arguments"] = args;
            }
            if (node.value("children").isArray()) {
                auto children = node.value("children").toArray();
                for (qsizetype j = 0; j < children.size(); ++j)
                    children[j] = self(self, children[j].toObject(), depth + 1);
                node["children"] = children;
            }
            return node;
        };
        if (const auto root = entry.value("root"); root.isObject())
            entry["root"] = walk(walk, root.toObject(), 0);
        templates[i] = entry;
    }
    ui["templates"] = templates;
    return sites;
}

} // namespace

bool Window::relocateProjectFile(const QString& path, const QString& destination, Project updated, bool asset)
{
    if (debugging_ || publishingBatch_ || runner_.state() != QProcess::NotRunning) {
        showStatus(tr("Stop the active session before moving a project file."));
        return false;
    }
    commitProperties();
    const QDir root(QFileInfo(projectPath_).absolutePath());
    const auto from = root.relativeFilePath(path);
    const auto to = root.relativeFilePath(destination);
    const auto fail = [&](const QString& message) {
        diagnosticFor("FL106", message);
        return false;
    };
    if (!insideProject(from) || !insideProject(to) || QDir::cleanPath(destination) != destination ||
        QFileInfo(path).isSymLink() || QFileInfo(path).canonicalFilePath() != path)
        return fail(tr("Choose a file and destination inside the project folder."));
    if (QFileInfo(destination).exists() || QFileInfo(destination).isSymLink())
        return fail(tr("A file already exists at %1.").arg(destination));
    auto parent = root;
    const auto folders = to.split('/');
    for (qsizetype i = 0; i + 1 < folders.size(); ++i) {
        const auto folder = parent.filePath(folders[i]);
        const QFileInfo info(folder);
        if (info.isSymLink() || (info.exists() && !info.isDir()))
            return fail(tr("The destination folder cannot be used. %1").arg(folder));
        parent = QDir(folder);
    }
    if (const auto valid = validate(updated); !valid)
        return fail(QString::fromStdString(valid.error()));
    const auto manifestBefore = bytesAt(projectPath_);
    const auto currentProject = storage::readProject(projectPath_);
    if (!manifestBefore || !currentProject || *currentProject != project_)
        return fail(tr("The project settings changed on disk. Reopen the project before moving a file."));
    const auto movedRevision = Sheet::fileRevision(path);
    if (movedRevision.isEmpty() || movedRevision == "unreadable")
        return fail(tr("Could not read %1.").arg(from));
    if (const auto* tab = openTab(path); tab && tab->diskRevision() != movedRevision)
        return fail(tr("Review changes on disk in %1 before moving it.").arg(from));

    QMap<QString, Rewrite> rewrites;
    QStringList preview{tr("%1 → %2").arg(from, to), tr("Update the project file registration.")};
    QStringList review;
    const bool moduleMove = sheetKind(from.toStdString()) == SheetKind::Module;
    if (moduleMove || asset) {
        QStringList sources;
        for (const auto& sheet : project_.sheets)
            sources.append(sheetPath(sheet));
        for (const auto& module : project_.imports)
            sources.append(sheetPath(module));
        QSet<QString> seen;
        auto quoted = QJsonDocument(QJsonArray{to}).toJson(QJsonDocument::Compact);
        quoted = quoted.mid(1, quoted.size() - 2);
        for (qsizetype i = 0; i < sources.size(); ++i) {
            const auto requested = sources.at(i);
            const auto sourcePath = QFileInfo(requested).canonicalFilePath();
            if (sourcePath.isEmpty())
                return fail(tr("Could not inspect references in %1.").arg(requested));
            if (seen.contains(sourcePath))
                continue;
            seen.insert(sourcePath);
            auto* tab = openTab(sourcePath);
            auto loaded = tab ? std::expected<Document, QString>(tab->document()) : storage::readDocument(sourcePath);
            if (!loaded)
                return fail(tr("Could not inspect references in %1. %2").arg(sourcePath, loaded.error()));
            const QDir oldFolder(QFileInfo(sourcePath).absolutePath());
            const QDir newFolder(sourcePath == path ? QFileInfo(destination).absolutePath() : oldFolder.path());
            const auto baseChanged = oldFolder != newFolder;
            int imports = 0;
            for (auto& dependency : loaded->imports) {
                const auto original = oldFolder.absoluteFilePath(QString::fromStdString(dependency));
                sources.append(original);
                const auto canonical = QFileInfo(original).canonicalFilePath();
                if (moduleMove && (baseChanged || canonical == path)) {
                    dependency = newFolder.relativeFilePath(canonical == path ? destination : QDir::cleanPath(original)).toStdString();
                    ++imports;
                }
            }
            if (moduleMove && baseChanged && loaded->native) {
                const auto rebase = [&](std::string& reference) {
                    if (!reference.empty() && QDir::isRelativePath(QString::fromStdString(reference))) {
                        reference = newFolder.relativeFilePath(oldFolder.absoluteFilePath(QString::fromStdString(reference))).toStdString();
                        ++imports;
                    }
                };
                for (auto& artifact : loaded->native->artifacts) {
                    rebase(artifact.library);
                    for (auto& archive : artifact.archives)
                        rebase(archive);
                }
            }
            const auto changes = asset ? relocateAssetPath(*loaded, from.toStdString(), quoted.toStdString()) : AssetPathChanges{};
            const auto label = root.relativeFilePath(sourcePath);
            if (imports)
                preview.append(tr("%1 · %2 import or native artifact path(s)").arg(label).arg(imports));
            for (const auto& block : changes.updatedBlocks)
                preview.append(tr("%1 · asset reference in block %2").arg(label, QString::fromStdString(block)));
            for (const auto& block : changes.reviewBlocks)
                review.append(tr("%1 · block %2").arg(label, QString::fromStdString(block)));
            if (imports || !changes.updatedBlocks.empty()) {
                if (!insideProject(label))
                    return fail(tr("The move would require editing an external dependency. %1").arg(sourcePath));
                if (tab && (!tab->history().isClean() || tab->diskRevision() != Sheet::fileRevision(sourcePath)))
                    return fail(tr("Save or reconcile changes in %1 before moving this file.").arg(label));
                const auto before = bytesAt(sourcePath);
                if (!before)
                    return fail(before.error());
                rewrites.insert(sourcePath, {*before, QJsonDocument(storage::encode(*loaded)).toJson(), std::move(*loaded)});
            }
        }
    }
    if (asset) {
        const auto inspect = [&](const auto& files, bool layout) -> std::expected<void, QString> {
            for (const auto& name : files) {
                const auto file = sheetPath(name);
                const auto before = bytesAt(file);
                if (!before || QFileInfo(file).canonicalFilePath() != file)
                    return std::unexpected(tr("Could not safely update references in %1.").arg(file));
                auto content = QJsonDocument::fromJson(*before).object();
                if (content["format"] != (layout ? "flowlang.ui" : "flowlang.data"))
                    return std::unexpected(tr("Could not inspect asset references in %1.").arg(file));
                const auto sites = layout ? rewriteUiAssets(content, from, to) : rewriteAssetCells(content, from, to);
                for (const auto& site : sites)
                    preview.append(site.row < 0 ? tr("%1 · %2 · %3").arg(QString::fromStdString(name), site.name, site.field) :
                        tr("%1 · %2 · row %3 · %4").arg(QString::fromStdString(name), site.name)
                            .arg(site.row + 1).arg(site.field));
                if (!sites.isEmpty())
                    rewrites.insert(file, {*before, QJsonDocument(content).toJson(), std::nullopt});
            }
            return {};
        };
        if (auto result = inspect(project_.dataFiles, false); !result)
            return fail(result.error());
        if (auto result = inspect(project_.uiFiles, true); !result)
            return fail(result.error());
    }

    StudioDialog dialog(this);
    dialog.setObjectName("projectFileMovePreview");
    dialog.setWindowTitle(tr("Review Project File Move"));
    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(tr("Review the file move and the references Studio will update."), &dialog));
    if (!review.empty()) {
        preview.append(QString{});
        preview.append(tr("Review these paths by hand. Studio could not determine which asset they use."));
        preview.append(review);
    }
    auto* details = new QPlainTextEdit(preview.join('\n'), &dialog);
    details->setObjectName("projectFileMoveChanges");
    details->setReadOnly(true);
    layout->addWidget(details, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* move = buttons->addButton(tr("Apply Move"), QDialogButtonBox::AcceptRole);
    move->setObjectName("applyProjectFileMove");
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(700, 420);
    if (dialog.exec() != QDialog::Accepted)
        return false;

    if (Sheet::fileRevision(path) != movedRevision || bytesAt(projectPath_) != manifestBefore)
        return fail(tr("A file changed during the preview. Review the move again."));
    for (auto it = rewrites.cbegin(); it != rewrites.cend(); ++it)
        if (bytesAt(it.key()) != std::expected<QByteArray, QString>(it->before))
            return fail(tr("%1 changed during the preview. Review the move again.").arg(it.key()));
    if (!QDir().mkpath(QFileInfo(destination).absolutePath()) || !QFile::rename(path, destination))
        return fail(tr("Could not move %1 to %2.").arg(from, to));

    QStringList written;
    QString error;
    for (auto it = rewrites.cbegin(); it != rewrites.cend(); ++it) {
        if (const auto result = storage::writeBytes(it.key() == path ? destination : it.key(), it->after); !result) {
            error = result.error();
            break;
        }
        written.append(it.key());
    }
    if (error.isEmpty())
        if (const auto result = storage::write(projectPath_, updated); !result)
            error = result.error();
    if (!error.isEmpty()) {
        QStringList remaining;
        for (const auto& file : written) {
            const auto actual = file == path ? destination : file;
            if (!storage::writeBytes(actual, rewrites[file].before))
                remaining.append(actual);
        }
        if (!QFile::rename(destination, path))
            remaining.append(destination);
        if (!remaining.isEmpty())
            error += tr("\nCould not roll back %1.").arg(remaining.join(", "));
        return fail(error);
    }

    project_ = std::move(updated);
    if (pendingRecovery_.contains(from))
        pendingRecovery_[to] = pendingRecovery_.take(from);
    alertedDiskRevisions_.remove(path);
    for (auto& [navigationPath, block] : navigationHistory_)
        if (navigationPath == path)
            navigationPath = destination;
    if (auto* tab = openTab(path)) {
        tab->setPath(destination);
        const auto index = tabs_->indexOf(tab);
        const auto title = QFileInfo(destination).fileName();
        tabs_->setTabText(index, title + (tab->history().isClean() ? QString{} : "*"));
        if (auto* slot = tabs_->tabBar()->tabButton(index, QTabBar::RightSide))
            if (auto* button = slot->findChild<QToolButton*>()) {
                button->setToolTip(tr("Close %1").arg(title));
                button->setAccessibleName(button->toolTip());
            }
    }
    for (auto it = rewrites.begin(); it != rewrites.end(); ++it)
        if (auto* tab = openTab(it.key() == path ? destination : it.key()); tab && it->sheet)
            tab->loadRefactoredDocument(std::move(*it->sheet));
    updateExplorer();
    updateProperties();
    saveWorkspace();
    showStatus(tr("Moved %1 to %2.").arg(from, to));
    return true;
}

void Window::findAssetUses(const QString& relative)
{
    if (relative.isEmpty() || projectPath_.isEmpty())
        return;
    commitProperties();
    const QDir root(QFileInfo(projectPath_).absolutePath());
    StudioDialog dialog(this);
    dialog.setObjectName("assetUsesDialog");
    dialog.setWindowTitle(tr("Asset Uses · %1").arg(QFileInfo(relative).fileName()));
    auto* column = new QVBoxLayout(&dialog);
    auto* results = new QTreeWidget(&dialog);
    results->setObjectName("assetUsesList");
    results->setRootIsDecorated(false);
    results->setHeaderLabels({tr("File"), tr("Location"), tr("Reference")});
    results->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    results->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    results->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    column->addWidget(results, 1);
    const auto add = [&](const QString& file, const QString& display, const QString& target, int row, bool review) {
        auto* item = new QTreeWidgetItem(results, {root.relativeFilePath(file), display, review ? tr("Review") : tr("Exact")});
        item->setData(0, Qt::UserRole, file);
        item->setData(0, Qt::UserRole + 1, target);
        item->setData(0, Qt::UserRole + 2, row);
        if (review)
            item->setToolTip(2, tr("Studio could not determine which file this expression uses at runtime."));
    };
    QStringList sources;
    for (const auto& source : project_.sheets)
        sources.append(sheetPath(source));
    for (const auto& source : project_.imports)
        sources.append(sheetPath(source));
    QSet<QString> seen;
    QStringList unavailable;
    auto literal = QJsonDocument(QJsonArray{relative}).toJson(QJsonDocument::Compact);
    literal = literal.sliced(1, literal.size() - 2);
    for (qsizetype i = 0; i < sources.size(); ++i) {
        const auto requested = sources[i];
        const auto file = QFileInfo(requested).canonicalFilePath();
        if (file.isEmpty()) {
            unavailable.append(root.relativeFilePath(requested));
            continue;
        }
        if (seen.contains(file))
            continue;
        seen.insert(file);
        const auto* tab = openTab(file);
        auto document = tab ? std::expected<Document, QString>(tab->document()) : storage::readDocument(file);
        if (!document) {
            unavailable.append(root.relativeFilePath(file));
            continue;
        }
        for (const auto& dependency : document->imports)
            sources.append(QFileInfo(file).absoluteDir().filePath(QString::fromStdString(dependency)));
        const auto sites = relocateAssetPath(*document, relative.toStdString(), literal.toStdString());
        for (const auto& block : sites.updatedBlocks) {
            const auto id = QString::fromStdString(block);
            add(file, tr("Block %1").arg(id), id, -1, false);
        }
        for (const auto& block : sites.reviewBlocks) {
            const auto id = QString::fromStdString(block);
            add(file, tr("Block %1").arg(id), id, -1, true);
        }
    }
    const auto inspect = [&](const auto& files, bool layout) {
        for (const auto& name : files) {
            const auto file = sheetPath(name);
            const auto bytes = bytesAt(file);
            auto content = bytes ? QJsonDocument::fromJson(*bytes).object() : QJsonObject{};
            if (content["format"] != (layout ? "flowlang.ui" : "flowlang.data")) {
                unavailable.append(QString::fromStdString(name));
                continue;
            }
            const auto sites = layout ? rewriteUiAssets(content, relative, relative) : rewriteAssetCells(content, relative, relative);
            for (const auto& site : sites)
                add(file, site.row < 0 ? tr("%1 · %2").arg(site.name, site.field) :
                    tr("%1 · row %2 · %3").arg(site.name).arg(site.row + 1).arg(site.field), site.name, site.row, false);
        }
    };
    inspect(project_.dataFiles, false);
    inspect(project_.uiFiles, true);
    auto* status = new QLabel(results->topLevelItemCount() ? tr("%1 references found").arg(results->topLevelItemCount()) :
        tr("No references found."), &dialog);
    if (!unavailable.isEmpty()) {
        unavailable.removeDuplicates();
        status->setText(status->text() + '\n' + tr("Could not inspect %1.").arg(unavailable.join(", ")));
    }
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    column->addWidget(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* open = buttons->addButton(tr("Go to Reference"), QDialogButtonBox::ActionRole);
    open->setObjectName("openAssetUse");
    open->setEnabled(results->topLevelItemCount() != 0);
    if (auto* first = results->topLevelItem(0))
        results->setCurrentItem(first);
    connect(results, &QTreeWidget::currentItemChanged, open, [open](auto* item) { open->setEnabled(item != nullptr); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(open, &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(results, &QTreeWidget::itemActivated, &dialog, &QDialog::accept);
    column->addWidget(buttons);
    dialog.resize(760, 425);
    if (dialog.exec() == QDialog::Accepted)
        if (const auto* item = results->currentItem()) {
            const auto path = item->data(0, Qt::UserRole).toString();
            const auto target = item->data(0, Qt::UserRole + 1).toString();
            if (path.endsWith(".data"))
                openData(path, target, item->data(0, Qt::UserRole + 2).toInt());
            else if (path.endsWith(".ui"))
                openUiLayout(path, target);
            else
                navigateTo(path, target);
        }
}

} // namespace flow::studio
