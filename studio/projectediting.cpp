#include "studio/window.h"
#include "studio/dialog.h"

#include "compiler/expression.h"
#include "compiler/refactor.h"
#include "studio/sheet.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QTreeWidget>

#include <algorithm>
#include <map>
#include <set>

namespace flow::studio {
namespace {

struct SearchEntry {
    QString path;
    QString block;
    QString caption;
    QString details;
};

void indexBlocks(const QJsonArray& blocks, const QString& path, std::vector<SearchEntry>& entries)
{
    static const QRegularExpression wordBoundary("([a-z])([A-Z])");
    for (const auto& value : blocks) {
        auto block = value.toObject();
        const auto id = block.take("id").toString();
        const auto kind = block.take("kind").toString();
        const auto actions = block.take("actions").toArray();
        const auto conditions = block.take("conditions").toArray();
        auto caption = kind;
        caption.replace(wordBoundary, "\\1 \\2");
        if (!caption.isEmpty())
            caption[0] = caption[0].toUpper();
        if (kind == "applicationStart") caption = QObject::tr("On Application Start");
        if (kind == "invoke") caption = QObject::tr("Call");
        if (kind == "routine") caption = QObject::tr("Function");
        if (kind.startsWith("scene") && kind != "scene")
            caption = QObject::tr("On %1").arg(caption.mid(6));
        QStringList details;
        const auto collect = [&](const auto& self, const QJsonValue& field) -> void {
            if (field.isString() && !field.toString().isEmpty())
                details.push_back(field.toString());
            else if (field.isObject())
                for (const auto& child : field.toObject()) self(self, child);
            else if (field.isArray())
                for (const auto& child : field.toArray()) self(self, child);
        };
        collect(collect, block);
        entries.push_back({path, id, caption, details.join(QStringLiteral(" · "))});
        indexBlocks(conditions, path, entries);
        indexBlocks(actions, path, entries);
    }
}

struct Selection {
    std::string parent;
    std::size_t first = 0;
    std::vector<Block> blocks;
};

std::optional<Selection> selectedActions(const Document& document, const std::vector<std::string>& ids)
{
    if (ids.empty())
        return std::nullopt;
    const auto find = [&](const auto& self, const Block& parent) -> std::optional<Selection> {
        const auto& children = parent.children;
        for (std::size_t i = 0; i < children.size(); ++i) {
            if (std::ranges::find(ids, children[i].id) != ids.end()) {
                if (ids.size() > children.size() - i)
                    return std::nullopt;
                auto slice = std::span(children).subspan(i, ids.size());
                if (std::ranges::all_of(slice, [&](const Block& block) {
                    return !block.disabled && (isAction(block) || std::holds_alternative<Comment>(block.content)) &&
                        std::ranges::find(ids, block.id) != ids.end();
                }))
                    return Selection{parent.id, i, {slice.begin(), slice.end()}};
                return std::nullopt;
            }
            if (auto nested = self(self, children[i]))
                return nested;
        }
        return std::nullopt;
    };
    for (const auto& root : document.blocks)
        if (auto selection = find(find, root))
            return selection;
    return std::nullopt;
}

DeclaredType declaredType(std::string name)
{
    if (const auto scalar = builtinType(name))
        return *scalar;
    return name;
}

std::string displayType(const Program& program, ValueType type)
{
    if (type.isRecord()) return program.records.at(type.index).name;
    if (type.isEnum()) return program.enums.at(type.index).name;
    if (type.isCollection()) {
        const auto& collection = program.collections.at(type.index);
        return std::string(collectionName(collection.kind)) + "<" +
            (collection.kind == CollectionKind::Dictionary ? "string, " : "") +
            displayType(program, collection.item) + ">";
    }
    return std::string(typeName(type.scalar));
}

struct Extraction {
    std::vector<Parameter> inputs;
    std::optional<Parameter> output;
    std::optional<std::string> assignment;
};

std::expected<Extraction, QString> inspectExtraction(std::vector<Document>& documents, const Document& source,
                                                     const Selection& selection, const SourceLocation* test)
{
    auto program = analyze(documents, true, nullptr, test);
    if (!program)
        return std::unexpected(QString::fromStdString(program.error().message));

    const auto included = [&](std::string_view block) {
        return std::ranges::find(selection.blocks, block, &Block::id) != selection.blocks.end();
    };
    std::map<std::string, const Statement*> statements;
    bool specialized = false;
    const auto walk = [&](const auto& self, const std::vector<Statement>& body) -> void {
        for (const auto& statement : body) {
            if (statement.debugPoint) {
                const auto& location = program->debugPoints.at(*statement.debugPoint).location;
                if (location.documentId == source.id && included(location.blockId) &&
                    !statements.emplace(location.blockId, &statement).second)
                    specialized = true;
            }
            self(self, statement.children);
            self(self, statement.otherwise);
            if (const auto* scene = std::get_if<TickScene>(&statement.content)) {
                self(self, scene->draw);
                self(self, scene->suspend);
                self(self, scene->resume);
            }
        }
    };
    walk(walk, program->body);
    for (const auto& function : program->functions)
        walk(walk, function.body);
    if (statements.empty() || specialized)
        return std::unexpected(QObject::tr("Select actions with a single compiled scope."));

    const auto first = std::ranges::find_if(selection.blocks, [&](const Block& block) { return statements.contains(block.id); });
    const auto& visible = program->debugPoints.at(*statements.at(first->id)->debugPoint).bindings;
    const auto external = [&](const Variable& variable) {
        return std::ranges::find_if(visible, [&](const DebugBinding& binding) {
            return !variable.global && !binding.address.variable.global && binding.address.variable.index == variable.index;
        });
    };
    std::set<std::string> captured;
    const auto read = [&](const auto& self, const Expression& expression) -> void {
        if (const auto* variable = std::get_if<Variable>(&expression.value)) {
            if (const auto binding = external(*variable); binding != visible.end())
                captured.insert(binding->name);
        } else if (const auto* operation = std::get_if<Operation>(&expression.value)) {
            for (const auto& operand : operation->operands)
                self(self, operand);
        }
    };

    Extraction plan;
    for (const auto& block : selection.blocks) {
        if (std::holds_alternative<Comment>(block.content))
            continue;
        const auto statement = statements.find(block.id);
        if (statement == statements.end())
            return std::unexpected(QObject::tr("Every selected action must compile in the same scope."));
        const auto& ir = statement->second->content;
        const auto* store = std::get_if<Store>(&ir);
        if (store) {
            if (const auto binding = external(store->target.variable); binding != visible.end()) {
                const auto* assignment = std::get_if<SetVariable>(&block.content);
                if (&block != &selection.blocks.back() || plan.output || !assignment ||
                    assignment->operation != AssignmentOperation::Set || !store->target.fields.empty())
                    return std::unexpected(QObject::tr("Leave writes to outside locals at the call site, or select one plain assignment as the final action."));
                plan.output = Parameter{binding->name, declaredType(binding->typeName)};
                plan.assignment = assignment->value;
            }
            read(read, store->value);
        } else if (const auto* expression = std::get_if<Expression>(&ir)) {
            read(read, *expression);
        } else if (const auto* call = std::get_if<Evaluate>(&ir)) {
            read(read, call->expression);
        } else if (const auto* change = std::get_if<CollectionChange>(&ir)) {
            read(read, change->collection);
            if (change->index) read(read, *change->index);
            if (change->value) read(read, *change->value);
        } else {
            return std::unexpected(QObject::tr("Extract a sequence of declarations, assignments, collection actions, or calls."));
        }

        const auto* local = std::get_if<Local>(&block.content);
        const auto* call = std::get_if<Invoke>(&block.content);
        if (!store || (!local && !(call && call->declareResult)))
            continue;
        const auto uses = refactorSymbol(documents, {{source.id, block.id}, {}, true}, {}, test);
        if (!uses)
            return std::unexpected(QString::fromStdString(uses.error().message));
        if (std::ranges::any_of(*uses, [&](const ReferenceUse& use) {
            return use.location.documentId != source.id || !included(use.location.blockId);
        })) {
            if (plan.output || (local && local->declaration.constant))
                return std::unexpected(QObject::tr("Extract Function can return one mutable local used after the selection."));
            plan.output = Parameter{local ? local->declaration.name : call->destination,
                declaredType(displayType(*program, store->target.type))};
        }
    }
    if (captured.contains("self"))
        return std::unexpected(QObject::tr("Leave actions that use self in their method."));
    for (const auto& binding : visible)
        if (captured.contains(binding.name))
            plan.inputs.push_back({binding.name, declaredType(binding.typeName)});
    return plan;
}

} // namespace

void Window::searchProject()
{
    if (projectPath_.isEmpty()) {
        showStatus(tr("Open a project to search its sheets."));
        return;
    }
    std::vector<SearchEntry> entries;
    const auto index = [&](const Document& document, const QString& path) {
        if (!document.generatedData && !document.native)
            indexBlocks(storage::encode(document).value("blocks").toArray(), path, entries);
    };
    if (const auto sources = projectSources(nullptr, {}, nullptr, true)) {
        for (std::size_t i = 0; i < sources->documents.size(); ++i)
            index(sources->documents[i], sources->paths.at(i));
    } else {
        QSet<QString> seen;
        const auto scan = [&](const auto& self, const QString& path) -> void {
            if (seen.contains(path))
                return;
            seen.insert(path);
            auto source = [&]() -> std::expected<Document, QString> {
                if (const auto* tab = openTab(path))
                    return tab->document();
                return storage::readDocument(path);
            }();
            if (!source)
                return;
            index(*source, path);
            for (const auto& dependency : source->imports)
                self(self, QFileInfo(QFileInfo(path).absoluteDir().filePath(QString::fromStdString(dependency))).absoluteFilePath());
        };
        for (const auto* paths : {&project_.sheets, &project_.imports})
            for (const auto& path : *paths)
                scan(scan, sheetPath(path));
    }

    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("Find in Project"));
    dialog.resize(850, 480);
    auto* layout = new QVBoxLayout(&dialog);
    auto* query = new QLineEdit(&dialog);
    query->setObjectName("projectSearchText");
    query->setPlaceholderText(tr("Search blocks, expressions, comments, or names"));
    layout->addWidget(query);
    auto* results = new QTreeWidget(&dialog);
    results->setObjectName("projectSearchResults");
    results->setHeaderLabels({tr("Sheet"), tr("Block"), tr("Matches")});
    results->setRootIsDecorated(false);
    results->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    results->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(results);
    auto* status = new QLabel(&dialog);
    layout->addWidget(status);
    const auto filter = [&] {
        results->clear();
        const auto needle = query->text().trimmed();
        if (needle.isEmpty()) {
            status->clear();
            return;
        }
        int matches = 0;
        for (const auto& entry : entries) {
            const auto file = QFileInfo(entry.path).fileName();
            if (!(file + ' ' + entry.caption + ' ' + entry.details).contains(needle, Qt::CaseInsensitive))
                continue;
            if (++matches > 500)
                continue;
            auto* item = new QTreeWidgetItem(results, {file, entry.caption, entry.details});
            item->setData(0, Qt::UserRole, entry.path);
            item->setData(0, Qt::UserRole + 1, entry.block);
            item->setToolTip(2, entry.details);
        }
        if (results->topLevelItemCount())
            results->setCurrentItem(results->topLevelItem(0));
        status->setText(matches > 500 ? tr("Showing 500 of %1 matches. Refine your search to narrow the results.").arg(matches) :
            tr("%n matching block(s)", nullptr, matches));
    };
    const auto open = [&](QTreeWidgetItem* item) {
        if (!item)
            return;
        navigateTo(item->data(0, Qt::UserRole).toString(), item->data(0, Qt::UserRole + 1).toString());
        dialog.accept();
    };
    connect(query, &QLineEdit::textChanged, &dialog, filter);
    connect(query, &QLineEdit::returnPressed, &dialog, [&] { open(results->currentItem()); });
    auto* down = new QShortcut(QKeySequence(Qt::Key_Down), query);
    down->setContext(Qt::WidgetShortcut);
    connect(down, &QShortcut::activated, &dialog, [&] {
        if (results->currentItem())
            results->setFocus();
    });
    connect(results, &QTreeWidget::itemActivated, &dialog, open);
    query->setFocus();
    dialog.exec();
}

void Window::navigateTo(const QString& path, const QString& block)
{
    const auto* before = currentSheet();
    const std::pair origin{before ? before->path() : QString{},
        before ? QString::fromStdString(before->selectedId()) : QString{}};
    openSheet(path);
    if (auto* sheet = currentSheet(); sheet && sheet->path() == path) {
        if (!origin.first.isEmpty() && origin != std::pair{path, block})
            navigationHistory_.push_back(origin);
        if (!block.isEmpty())
            sheet->selectBlock(block.toStdString());
    }
}

void Window::navigateBack()
{
    if (navigationHistory_.empty())
        return;
    auto [path, block] = std::move(navigationHistory_.back());
    navigationHistory_.pop_back();
    openSheet(path);
    if (auto* sheet = currentSheet(); sheet && sheet->path() == path && !block.isEmpty())
        sheet->selectBlock(block.toStdString());
}

void Window::extractFunction()
{
    auto* sheet = currentSheet();
    if (!sheet || debugging_)
        return;
    const auto& source = sheet->document();
    const auto selection = selectedActions(source, sheet->selectedIds());
    if (!selection) {
        showStatus(tr("Select adjacent actions in the same block to extract a function."));
        return;
    }
    const auto test = containingTest(source, selection->blocks.front().id);
    auto sources = projectSources(nullptr, {}, nullptr, test.has_value());
    if (!sources) {
        showStatus(sources.error());
        return;
    }
    const auto plan = inspectExtraction(sources->documents, source, *selection, test ? &*test : nullptr);
    if (!plan) {
        QMessageBox::information(this, tr("Extract Function"), plan.error());
        return;
    }

    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("Extract Function"));
    dialog.setMinimumWidth(470);
    auto* form = new QFormLayout(&dialog);
    auto* name = new QLineEdit(tr("ExtractedFunction"), &dialog);
    name->setObjectName("extractedFunctionName");
    form->addRow(tr("Function name"), name);
    QStringList inputs;
    for (const auto& input : plan->inputs)
        inputs.push_back(QString::fromStdString(input.name) + " · " + QString::fromUtf8(typeName(input.type)));
    form->addRow(tr("Parameters"), new QLabel(inputs.isEmpty() ? tr("None") : inputs.join('\n'), &dialog));
    form->addRow(tr("Returns"), new QLabel(plan->output ?
        QString::fromStdString(plan->output->name) + " · " + QString::fromUtf8(typeName(plan->output->type)) : tr("void"), &dialog));
    auto* status = new QLabel(&dialog);
    status->setWordWrap(true);
    form->addRow(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("applyExtractFunction");
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto functionName = name->text().trimmed().toStdString();
        if (!validIdentifier(functionName) || functionName == "self") {
            status->setText(tr("Enter a valid function name."));
            return;
        }
        if (std::ranges::any_of(sources->documents, [&](const Document& document) {
            return document.module == source.module && std::ranges::any_of(document.blocks, [&](const Block& block) {
                const auto* routine = std::get_if<Routine>(&block.content);
                return routine && routine->owner.empty() && routine->name == functionName;
            });
        })) {
            status->setText(tr("Choose a name that is unused in this module."));
            return;
        }

        auto replacement = source;
        auto& body = findBlock(replacement, selection->parent)->children;
        auto begin = body.begin() + selection->first;
        auto insert = body.erase(begin, begin + selection->blocks.size());
        Invoke call{functionName, {}, plan->output ? plan->output->name : std::string{},
            plan->output.has_value() && !plan->assignment};
        for (const auto& input : plan->inputs)
            call.arguments.push_back(input.name);
        const auto callId = storage::newId();
        body.insert(insert, Block{callId, std::move(call), {}});
        Block function{storage::newId(), Routine{functionName, {},
            plan->output ? plan->output->type : DeclaredType{Type::Void}, plan->inputs}, selection->blocks};
        if (plan->assignment)
            function.children.back().content = Return{*plan->assignment};
        else if (plan->output)
            function.children.push_back({storage::newId(), Return{plan->output->name}, {}});

        const bool separate = source.kind == SheetKind::Scene || source.kind == SheetKind::Tests;
        if (!separate)
            replacement.blocks.push_back(function);
        Document extracted{storage::newId(), {std::move(function)}, SheetKind::Functions};
        auto draft = sources->documents;
        const auto current = std::ranges::find(draft, source.id, &Document::id);
        if (current == draft.end()) {
            status->setText(tr("Open a source sheet registered in the project."));
            return;
        }
        auto imports = current->importedModules;
        *current = replacement;
        current->importedModules = imports;
        if (separate) {
            auto linked = extracted;
            linked.importedModules = std::move(imports);
            draft.push_back(std::move(linked));
        }
        if (const auto compiled = analyze(draft, false, nullptr, test ? &*test : nullptr); !compiled) {
            status->setText(QString::fromStdString(compiled.error().message));
            return;
        }
        if (separate) {
            auto updated = project_;
            QString file = QString::fromStdString(functionName) + ".func";
            for (int suffix = 2; QFileInfo::exists(sheetPath(file.toStdString())) ||
                 QFileInfo(sheetPath(file.toStdString())).isSymLink(); ++suffix)
                file = QString::fromStdString(functionName) + QString::number(suffix) + ".func";
            const auto path = sheetPath(file.toStdString());
            updated.sheets.push_back(file.toStdString());
            if (auto result = storage::write(path, extracted); !result) {
                status->setText(result.error());
                return;
            }
            if (auto result = storage::write(projectPath_, updated); !result) {
                const auto orphan = QFile::remove(path) ? QString{} : tr("\nThe unregistered function sheet is at %1.").arg(path);
                status->setText(result.error() + orphan);
                return;
            }
            project_ = std::move(updated);
            updateExplorer();
        }
        sheet->applyExtraction(std::move(replacement), callId);
        dialog.accept();
    });
    name->selectAll();
    dialog.exec();
}

} // namespace flow::studio
