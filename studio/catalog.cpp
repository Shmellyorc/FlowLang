#include "studio/catalog.h"

#include "compiler/expression.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <map>
#include <set>

namespace flow::studio {
namespace {

const LibraryBlock blocks[] {
    {BlockKind::Comment, "Organization", "Comment", Icon::Comment, false},
    {BlockKind::Group, "Organization", "Group", Icon::Folder, false},
    {BlockKind::Global, "Variables", "Global Variable", Icon::Globe, false},
    {BlockKind::Local, "Variables", "Declare Local Variable", Icon::Text, true},
    {BlockKind::SetGlobal, "Variables", "Set Global", Icon::Number, true},
    {BlockKind::Set, "Variables", "Set Variable", Icon::Number, true},
    {BlockKind::Increase, "Variables", "Increase Variable", Icon::Number, true},
    {BlockKind::Decrease, "Variables", "Decrease Variable", Icon::Number, true},
    {BlockKind::Multiply, "Variables", "Multiply Variable", Icon::Number, true},
    {BlockKind::Divide, "Variables", "Divide Variable", Icon::Number, true},
    {BlockKind::Toggle, "Variables", "Toggle Boolean", Icon::Boolean, true},
    {BlockKind::Reset, "Variables", "Reset Variable", Icon::Number, true},
    {BlockKind::Start, "Events", "On Application Start", Icon::Flag, false},
    {BlockKind::SubEvent, "Conditions", "Comparison Sub-event", Icon::Compare, false},
    {BlockKind::ElseIf, "Conditions", "Else If", Icon::Compare, false},
    {BlockKind::Else, "Conditions", "Else", Icon::Compare, false},
    {BlockKind::Condition, "Conditions", "Comparison Condition", Icon::Compare, false},
    {BlockKind::HasValue, "Conditions", "If Optional Has Value", Icon::Compare, false},
    {BlockKind::IsOk, "Conditions", "If Result Succeeded", Icon::Compare, false},
    {BlockKind::Repeat, "Loops", "Repeat", Icon::Redo, false},
    {BlockKind::While, "Loops", "While", Icon::Redo, false},
    {BlockKind::For, "Loops", "For", Icon::Redo, false},
    {BlockKind::ForEach, "Loops", "For Each", Icon::Redo, false},
    {BlockKind::Break, "Loops", "Break", Icon::Stop, true},
    {BlockKind::Continue, "Loops", "Continue", Icon::Redo, true},
    {BlockKind::Function, "Functions", "Declare Function", Icon::File, false},
    {BlockKind::Method, "Functions", "Declare Method", Icon::File, false},
    {BlockKind::Return, "Functions", "Return", Icon::Undo, true},
    {BlockKind::Struct, "Types", "Struct", Icon::Panels, false},
    {BlockKind::ValueStruct, "Types", "Value Struct", Icon::Panels, false},
    {BlockKind::Enum, "Types", "Enum", Icon::Panels, false},
    {BlockKind::Optional, "Types", "Declare Optional Value", Icon::Text, true},
    {BlockKind::Result, "Types", "Declare Result", Icon::Text, true},
    {BlockKind::Array, "Collections", "Declare Array", Icon::Panels, true, true},
    {BlockKind::List, "Collections", "Declare List", Icon::Panels, true, true},
    {BlockKind::Dictionary, "Collections", "Declare Dictionary", Icon::Panels, true, true},
    {BlockKind::Stack, "Collections", "Declare Stack", Icon::Panels, true, true},
    {BlockKind::Queue, "Collections", "Declare Queue", Icon::Panels, true, true},
    {BlockKind::Push, "Collections", "Push to Stack", Icon::Add, true, true},
    {BlockKind::Pop, "Collections", "Pop from Stack", Icon::Close, true, true},
    {BlockKind::Enqueue, "Collections", "Enqueue", Icon::Add, true, true},
    {BlockKind::Dequeue, "Collections", "Dequeue", Icon::Close, true, true},
    {BlockKind::AppendItem, "Collections", "Append Item", Icon::Add, true, true},
    {BlockKind::SetItem, "Collections", "Set Item", Icon::Number, true, true},
    {BlockKind::RemoveItem, "Collections", "Remove Item", Icon::Close, true, true},
    {BlockKind::ClearCollection, "Collections", "Clear Collection", Icon::Close, true, true},
    {BlockKind::Print, "Console", "Console.Print", Icon::Print, true, true},
};

using Scope = std::map<std::string, Parameter, std::less<>>;

void addVariable(Scope& variables, const Parameter& item)
{
    variables.insert_or_assign(item.name, item);
}

DeclaredType typeFor(std::string_view name)
{
    if (const auto builtin = builtinType(name))
        return *builtin;
    return std::string(name);
}

DeclaredType importedType(const DeclaredType& type, const std::string& module)
{
    const auto* name = std::get_if<std::string>(&type);
    if (!name)
        return type;
    if (const auto outcome = outcomeTypeName(*name)) {
        const auto value = std::string(typeName(importedType(typeFor(outcome->value), module)));
        if (outcome->error.empty())
            return "Optional<" + value + ">";
        return "Result<" + value + ", " + std::string(typeName(importedType(typeFor(outcome->error), module))) + ">";
    }
    if (const auto collection = collectionTypeName(*name))
        return std::string(collectionName(collection->kind)) + "<" +
            (collection->kind == CollectionKind::Dictionary ? "string, " : "") +
            std::string(typeName(importedType(typeFor(collection->element), module))) + ">";
    return name->find('.') == name->npos ? module + "." + *name : *name;
}

void eventScope(const Block& block, Scope& names, bool& loop, bool& routine)
{
    if (const auto* declaration = std::get_if<Routine>(&block.content)) {
        routine = true;
        if (!declaration->owner.empty())
            addVariable(names, {"self", declaration->owner});
        for (const auto& parameter : declaration->parameters)
            addVariable(names, parameter);
    } else if (const auto* repeat = std::get_if<Repeat>(&block.content)) {
        loop = true;
        if (!repeat->index.empty())
            addVariable(names, {repeat->index, Type::Integer});
    } else if (const auto* counted = std::get_if<ForRange>(&block.content)) {
        loop = true;
        addVariable(names, {counted->index, Type::Integer});
    } else if (const auto* each = std::get_if<ForEach>(&block.content)) {
        loop = true;
        if (const auto source = names.find(each->collection); source != names.end()) {
            if (const auto collection = collectionTypeName(typeName(source->second.type))) {
                auto item = typeFor(collection->element);
                addVariable(names, {each->item, std::move(item)});
                if (!each->index.empty())
                    addVariable(names, {each->index, collection->kind == CollectionKind::Dictionary ?
                        Type::String : Type::Integer});
            }
        }
    } else if (std::holds_alternative<While>(block.content)) {
        loop = true;
    }
}

bool findScope(const Block& block, std::string_view id, Scope& names, bool& loop, bool& routine)
{
    if (!isEvent(block))
        return block.id == id;
    auto scoped = names;
    bool inLoop = loop;
    bool inRoutine = routine;
    eventScope(block, scoped, inLoop, inRoutine);
    const auto keep = [&] {
        names = std::move(scoped);
        loop = inLoop;
        routine = inRoutine;
        return true;
    };
    for (const auto& condition : block.conditions)
        if (condition.id == id)
            return keep();
    for (const auto& child : block.children) {
        if (findScope(child, id, scoped, inLoop, inRoutine))
            return keep();
        if (const auto* local = std::get_if<Local>(&child.content); local && !child.disabled)
            addVariable(scoped, {local->declaration.name, local->declaration.type});
    }
    return block.id == id && keep();
}

DeclaredType declared(const QString& text)
{
    auto type = text.toStdString();
    if (auto builtin = builtinType(type))
        return *builtin;
    return type;
}

} // namespace

void addTypes(QComboBox& combo, const SheetSymbols& symbols, bool allowVoid)
{
    for (int i = 0; i < static_cast<int>(Type::Count); ++i) {
        const auto value = static_cast<Type>(i);
        if (allowVoid || value != Type::Void)
            combo.addItem(QString::fromUtf8(typeName(value)));
    }
    QStringList elements{"i64", "string", "json"};
    for (const auto& type : symbols.records) {
        auto name = QString::fromStdString(type.name);
        combo.addItem(name);
        elements.push_back(name);
    }
    for (const auto& type : symbols.enums) {
        auto name = QString::fromStdString(type.name);
        combo.addItem(name);
        elements.push_back(name);
    }
    for (const auto& type : elements) {
        combo.addItem(QStringLiteral("Array<%1>").arg(type));
        combo.addItem(QStringLiteral("List<%1>").arg(type));
        combo.addItem(QStringLiteral("Dictionary<string, %1>").arg(type));
        combo.addItem(QStringLiteral("Stack<%1>").arg(type));
        combo.addItem(QStringLiteral("Queue<%1>").arg(type));
        combo.addItem(QStringLiteral("Optional<%1>").arg(type));
        combo.addItem(QStringLiteral("Result<%1, string>").arg(type));
    }
}

QString libraryToken(BlockKind kind)
{
    return QStringLiteral("builtin:%1").arg(static_cast<int>(kind));
}

std::span<const LibraryBlock> libraryBlocks()
{
    return blocks;
}

std::optional<BlockContent> makeBlock(BlockKind kind)
{
    switch (kind) {
    case BlockKind::Comment: return Comment{"Comment"};
    case BlockKind::Global: return Global{"value", Type::String, {}};
    case BlockKind::Local: return Local{{"temporary", Type::Integer, "0"}};
    case BlockKind::Start: return ApplicationStart{};
    case BlockKind::Print: return ConsolePrint{"\"\""};
    case BlockKind::SubEvent: return Compare{"0", Comparison::Equal, "0"};
    case BlockKind::Condition: return std::nullopt;
    case BlockKind::ElseIf: return ElseIf{"true"};
    case BlockKind::Else: return Else{};
    case BlockKind::SetGlobal: return SetGlobal{"value", "\"\""};
    case BlockKind::Set: return SetVariable{"temporary", "0"};
    case BlockKind::Increase: return SetVariable{"temporary", "1", AssignmentOperation::Increase};
    case BlockKind::Decrease: return SetVariable{"temporary", "1", AssignmentOperation::Decrease};
    case BlockKind::Multiply: return SetVariable{"temporary", "2", AssignmentOperation::Multiply};
    case BlockKind::Divide: return SetVariable{"temporary", "2", AssignmentOperation::Divide};
    case BlockKind::Toggle: return SetVariable{"flag", {}, AssignmentOperation::Toggle};
    case BlockKind::Reset: return SetVariable{"temporary", {}, AssignmentOperation::Reset};
    case BlockKind::Repeat: return Repeat{"3", "index"};
    case BlockKind::While: return While{"false"};
    case BlockKind::For: return ForRange{"1", "10", "1", "index"};
    case BlockKind::ForEach: return ForEach{"items", "item", "index"};
    case BlockKind::Break: return LoopControl::Break;
    case BlockKind::Continue: return LoopControl::Continue;
    case BlockKind::Group: return Group{"Group"};
    case BlockKind::Struct: return Record{"NewStruct", false, {{"value", Type::Integer}}};
    case BlockKind::ValueStruct: return Record{"NewValue", true, {{"value", Type::Integer}}};
    case BlockKind::Function: return Routine{"NewFunction", {}, Type::Void, {}};
    case BlockKind::Method: return Routine{"NewMethod", {}, Type::Void, {}};
    case BlockKind::Return: return Return{};
    case BlockKind::Enum: return Enum{"NewEnum", {"First", "Second"}};
    case BlockKind::Array: return Local{{"items", std::string("Array<i64>"), "Array(0, 0, 0)"}};
    case BlockKind::List: return Local{{"items", std::string("List<i64>"), "List()"}};
    case BlockKind::Dictionary: return Local{{"items", std::string("Dictionary<string, i64>"), "Dictionary()"}};
    case BlockKind::Stack: return Local{{"stack", std::string("Stack<i64>"), "Stack()"}};
    case BlockKind::Queue: return Local{{"queue", std::string("Queue<i64>"), "Queue()"}};
    case BlockKind::Push: return CollectionUpdate{CollectionOperation::Push, "stack", {}, "0"};
    case BlockKind::Pop: return CollectionUpdate{CollectionOperation::Pop, "stack", {}, {}};
    case BlockKind::Enqueue: return CollectionUpdate{CollectionOperation::Enqueue, "queue", {}, "0"};
    case BlockKind::Dequeue: return CollectionUpdate{CollectionOperation::Dequeue, "queue", {}, {}};
    case BlockKind::AppendItem: return CollectionUpdate{CollectionOperation::Append, "items", {}, "0"};
    case BlockKind::SetItem: return CollectionUpdate{CollectionOperation::Set, "items", "0", "0"};
    case BlockKind::RemoveItem: return CollectionUpdate{CollectionOperation::Remove, "items", "0", {}};
    case BlockKind::ClearCollection: return CollectionUpdate{CollectionOperation::Clear, "items", {}, {}};
    case BlockKind::Optional: return Local{{"maybeValue", std::string("Optional<i64>"), "None()"}};
    case BlockKind::Result: return Local{{"result", std::string("Result<string, string>"), "Ok(\"\")"}};
    case BlockKind::HasValue: return Compare{"maybeValue.HasValue", Comparison::Equal, "true"};
    case BlockKind::IsOk: return Compare{"result.IsOk", Comparison::Equal, "true"};
    }
    return std::nullopt;
}

SheetSymbols symbolsAt(std::span<const Document> documents, std::string_view document, std::string_view selected)
{
    SheetSymbols result;
    Scope variables;
    const auto active = std::ranges::find(documents, document, &Document::id);
    if (active == documents.end())
        return result;
    for (const auto& sheet : documents) {
        const bool sameModule = sheet.module == active->module;
        if (!sameModule && (sheet.module.empty() || !importsModule(*active, sheet.module)))
            continue;
        for (const auto& block : sheet.blocks) {
            const auto exportedOwner = [&](const std::string& owner) {
                return !owner.empty() && std::ranges::any_of(sheet.blocks, [&](const Block& candidate) {
                    const auto* record = std::get_if<Record>(&candidate.content);
                    return record && candidate.exported && record->name == owner;
                });
            };
            if (const auto* global = std::get_if<Global>(&block.content)) {
                if (sameModule)
                    addVariable(variables, {global->name, global->type});
            }
            else if (const auto* record = std::get_if<Record>(&block.content); record && (sameModule || block.exported)) {
                auto copy = *record;
                if (!sameModule) {
                    copy.name = sheet.module + "." + copy.name;
                    for (auto& field : copy.fields)
                        field.type = importedType(field.type, sheet.module);
                }
                result.records.push_back(std::move(copy));
            } else if (const auto* enumeration = std::get_if<Enum>(&block.content); enumeration && (sameModule || block.exported)) {
                result.enums.push_back({sameModule ? enumeration->name : sheet.module + "." + enumeration->name, enumeration->members});
            } else if (const auto* routine = std::get_if<Routine>(&block.content);
                       routine && (sameModule || block.exported || exportedOwner(routine->owner))) {
                auto signature = *routine;
                if (!sameModule) {
                    if (signature.owner.empty())
                        signature.name = sheet.module + "." + signature.name;
                    else
                        signature.owner = sheet.module + "." + signature.owner;
                    signature.result = importedType(signature.result, sheet.module);
                    for (auto& parameter : signature.parameters)
                        parameter.type = importedType(parameter.type, sheet.module);
                }
                result.routines.push_back({std::move(signature), sheet.id, block.id});
            }
        }
    }
    if (!selected.empty())
        for (const auto& block : active->blocks)
            if (findScope(block, selected, variables, result.inLoop, result.inRoutine))
                break;
    for (const auto& [name, item] : variables) {
        result.variables.push_back(item);
        if (const auto outcome = outcomeTypeName(typeName(item.type))) {
            result.variables.push_back({name + (outcome->error.empty() ? ".HasValue" : ".IsOk"), Type::Boolean});
            result.variables.push_back({name + ".Value", typeFor(outcome->value)});
            if (!outcome->error.empty())
                result.variables.push_back({name + ".Error", typeFor(outcome->error)});
        }
        const auto record = std::ranges::find(result.records, typeName(item.type), &Record::name);
        if (record != result.records.end())
            for (const auto& field : record->fields)
                result.variables.push_back({name + "." + field.name, field.type});
    }
    return result;
}

std::vector<Callable> callableTargets(const SheetSymbols& symbols)
{
    std::vector<Callable> result;
    for (const auto& [routine, document, block] : symbols.routines) {
        if (routine.owner.empty()) {
            result.push_back({routine.name, routine, document, block});
        } else {
            for (const auto& variable : symbols.variables)
                if (typeName(variable.type) == routine.owner)
                    result.push_back({variable.name + "." + routine.name, routine, document, block});
        }
    }
    return result;
}

Callable builtinCallable(const Builtin& builtin)
{
    Routine routine{std::string(builtin.name), {}, typeFor(builtin.result), {}};
    for (const auto& argument : builtin.arguments())
        routine.parameters.push_back({std::string(argument.name), argument.type});
    return {routine.name, std::move(routine)};
}

Invoke callBlock(const Callable& callable)
{
    Invoke result{callable.target, {}};
    for (const auto& parameter : callable.signature.parameters)
        result.arguments.emplace_back(defaultValue(parameter.type));
    return result;
}

std::optional<BlockContent> editDefinition(QWidget* parent, BlockContent content, const SheetSymbols& symbols,
                                           bool selectOwner)
{
    auto* record = std::get_if<Record>(&content);
    auto* routine = std::get_if<Routine>(&content);
    auto* enumeration = std::get_if<Enum>(&content);
    if (!record && !routine && !enumeration)
        return content;

    QDialog dialog(parent);
    dialog.setWindowTitle(enumeration ? QObject::tr("Enum") : record ? (record->byValue ? QObject::tr("Value Struct") : QObject::tr("Struct")) :
        (selectOwner || !routine->owner.empty() ? QObject::tr("Method") : QObject::tr("Function")));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* name = new QLineEdit(QString::fromStdString(record ? record->name : enumeration ? enumeration->name : routine->name), &dialog);
    name->setObjectName("definitionName");
    form->addRow(QObject::tr("Name"), name);
    name->selectAll();
    auto* owner = new QComboBox(&dialog);
    auto* result = new QComboBox(&dialog);
    if (routine) {
        if (selectOwner || !routine->owner.empty()) {
            for (const auto& value : symbols.records)
                if (validIdentifier(value.name))
                    owner->addItem(QString::fromStdString(value.name));
            owner->setCurrentText(QString::fromStdString(routine->owner));
            form->addRow(QObject::tr("Struct"), owner);
        } else {
            owner->hide();
        }
        result->setEditable(true);
        result->setInsertPolicy(QComboBox::NoInsert);
        addTypes(*result, symbols, true);
        result->setCurrentText(QString::fromUtf8(typeName(routine->result)));
        form->addRow(QObject::tr("Return type"), result);
    } else {
        owner->hide();
        result->hide();
    }
    auto* fields = new QTableWidget(0, enumeration ? 1 : 2, &dialog);
    fields->setObjectName("definitionFields");
    fields->setHorizontalHeaderLabels(enumeration ? QStringList{QObject::tr("Member")} : QStringList{record ? QObject::tr("Field") : QObject::tr("Parameter"), QObject::tr("Type")});
    fields->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    fields->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(fields);
    const auto add = [&](const Parameter& field) {
        const int row = fields->rowCount();
        fields->insertRow(row);
        fields->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(field.name)));
        if (enumeration)
            return;
        auto* type = new QComboBox(fields);
        type->setEditable(true);
        addTypes(*type, symbols);
        type->setCurrentText(QString::fromUtf8(typeName(field.type)));
        fields->setCellWidget(row, 1, type);
    };
    if (enumeration) {
        for (const auto& member : enumeration->members)
            add({member, Type::Void});
    } else {
        for (const auto& field : record ? record->fields : routine->parameters)
            add(field);
    }
    auto* addField = new QPushButton(enumeration ? QObject::tr("Add Member") : record ? QObject::tr("Add Field") : QObject::tr("Add Parameter"), &dialog);
    auto* remove = new QPushButton(QObject::tr("Remove Selected"), &dialog);
    auto* edits = new QHBoxLayout;
    edits->addWidget(addField);
    edits->addWidget(remove);
    edits->addStretch();
    layout->addLayout(edits);
    QObject::connect(addField, &QPushButton::clicked, &dialog, [&] {
        add({{}, Type::Integer});
        fields->editItem(fields->item(fields->rowCount() - 1, 0));
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (fields->currentRow() >= 0)
            fields->removeRow(fields->currentRow());
    });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto identifier = name->text().trimmed().toStdString();
        std::set<std::string> names;
        std::vector<Parameter> parameters;
        std::vector<std::string> members;
        for (int row = 0; row < fields->rowCount(); ++row) {
            const auto field = fields->item(row, 0)->text().trimmed().toStdString();
            const auto* editor = qobject_cast<QComboBox*>(fields->cellWidget(row, 1));
            const auto type = editor ? editor->currentText().trimmed() : QString{};
            if (!validIdentifier(field) || (!enumeration && type.isEmpty()) || !names.insert(field).second) {
                QMessageBox::warning(&dialog, dialog.windowTitle(), enumeration ? QObject::tr("Enter a distinct name in each row.") : QObject::tr("Enter a distinct name and type in each row."));
                return;
            }
            if (enumeration)
                members.push_back(field);
            else
                parameters.push_back({field, declared(type)});
        }
        if (!validIdentifier(identifier) || (routine && selectOwner && owner->currentText().isEmpty())) {
            QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Enter a valid name and choose the owning struct for a method."));
            return;
        }
        if (enumeration && members.empty()) {
            QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Add at least one enum member."));
            return;
        }
        if (enumeration)
            *enumeration = Enum{identifier, std::move(members)};
        else if (record)
            *record = Record{identifier, record->byValue, std::move(parameters)};
        else
            *routine = Routine{identifier, owner->currentText().toStdString(), declared(result->currentText()), std::move(parameters)};
        dialog.accept();
    });
    return dialog.exec() == QDialog::Accepted ? std::optional<BlockContent>(std::move(content)) : std::nullopt;
}

} // namespace flow::studio
