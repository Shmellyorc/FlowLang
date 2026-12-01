#include "studio/catalog.h"
#include "studio/dialog.h"

#include "compiler/analysis.h"
#include "compiler/expression.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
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
    {BlockKind::Constant, "Variables", "Declare Local Constant", Icon::Number, true},
    {BlockKind::SetGlobal, "Variables", "Set Global", Icon::Number, true},
    {BlockKind::Set, "Variables", "Set Variable", Icon::Number, true},
    {BlockKind::Increase, "Variables", "Increase Variable", Icon::Number, true},
    {BlockKind::Decrease, "Variables", "Decrease Variable", Icon::Number, true},
    {BlockKind::Multiply, "Variables", "Multiply Variable", Icon::Number, true},
    {BlockKind::Divide, "Variables", "Divide Variable", Icon::Number, true},
    {BlockKind::Toggle, "Variables", "Toggle Boolean", Icon::Boolean, true},
    {BlockKind::Reset, "Variables", "Reset Variable", Icon::Number, true},
    {BlockKind::Subscribe, "Events", "Subscribe", Icon::Add, true},
    {BlockKind::Unsubscribe, "Events", "Unsubscribe", Icon::Close, true},
    {BlockKind::Emit, "Events", "Emit", Icon::Flag, true},
    {BlockKind::Start, "Events", "On Application Start", Icon::Flag, false},
    {BlockKind::Test, "Testing", "Add Test…", Icon::Flag, false},
    {BlockKind::AssertTrue, "Testing", "Assert True", Icon::Compare, true},
    {BlockKind::AssertFalse, "Testing", "Assert False", Icon::Compare, true},
    {BlockKind::AssertEqual, "Testing", "Assert Equal", Icon::Compare, true},
    {BlockKind::AssertNear, "Testing", "Assert Near", Icon::Compare, true},
    {BlockKind::AssertHasValue, "Testing", "Assert Has Value", Icon::Compare, true},
    {BlockKind::AssertIsNone, "Testing", "Assert Is None", Icon::Compare, true},
    {BlockKind::AssertIsOk, "Testing", "Assert Is Ok", Icon::Compare, true},
    {BlockKind::AssertIsErr, "Testing", "Assert Is Err", Icon::Compare, true},
    {BlockKind::SceneEnter, "Scenes", "On Enter", Icon::Flag, false},
    {BlockKind::SceneUpdate, "Scenes", "On Update", Icon::Redo, false},
    {BlockKind::SceneDraw, "Scenes", "On Draw", Icon::Inspect, false},
    {BlockKind::SceneSuspend, "Scenes", "On Suspend", Icon::Pause, false},
    {BlockKind::SceneResume, "Scenes", "On Resume", Icon::Run, false},
    {BlockKind::SceneExit, "Scenes", "On Exit", Icon::Undo, false},
    {BlockKind::RunScenes, "Scenes", "Run Scenes", Icon::Run, true},
    {BlockKind::GoToScene, "Scenes", "Go to Scene", Icon::Chevron, true},
    {BlockKind::PushScene, "Scenes", "Push Scene", Icon::Add, true},
    {BlockKind::PopScene, "Scenes", "Pop Scene", Icon::Undo, true},
    {BlockKind::StopScenes, "Scenes", "Stop Scenes", Icon::Stop, true},
    {BlockKind::StartSceneTimer, "Scenes", "Start Scene Timer", Icon::Build, true},
    {BlockKind::CancelSceneTimer, "Scenes", "Cancel Scene Timer", Icon::Stop, true},
    {BlockKind::If, "Conditions", "If", Icon::Compare, false},
    {BlockKind::SubEvent, "Conditions", "Comparison Sub-event", Icon::Compare, false},
    {BlockKind::ElseIf, "Conditions", "Else If", Icon::Compare, false},
    {BlockKind::Else, "Conditions", "Else", Icon::Compare, false},
    {BlockKind::Match, "Conditions", "Match", Icon::Compare, false},
    {BlockKind::Case, "Conditions", "Case", Icon::Compare, false},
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
    {BlockKind::Constructor, "Types", "Declare Constructor", Icon::File, false},
    {BlockKind::Property, "Types", "Declare Computed Property", Icon::File, false},
    {BlockKind::Return, "Functions", "Return", Icon::Undo, true},
    {BlockKind::Unwrap, "Functions", "Unwrap or Return", Icon::Undo, true},
    {BlockKind::Defer, "Functions", "Defer", Icon::Undo, false},
    {BlockKind::Interface, "Types", "Interface", Icon::Panels, false},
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

DeclaredType importedType(const DeclaredType& type, const std::string& module, std::span<const TypeParameter> parameters = {})
{
    const auto* name = std::get_if<std::string>(&type);
    if (!name || std::ranges::find(parameters, *name, &TypeParameter::name) != parameters.end())
        return type;
    if (const auto application = typeApplication(*name)) {
        const auto base = application->name;
        const bool builtin = collectionTypeName(*name).has_value() || outcomeTypeName(*name).has_value();
        auto full = (builtin || base.contains('.') ? std::string{} : module + ".") + std::string(base) + "<";
        for (std::size_t i = 0; i < application->arguments.size(); ++i)
            full += (i ? ", " : "") + std::string(typeName(importedType(typeFor(application->arguments[i]), module, parameters)));
        return full + ">";
    }
    return name->find('.') == name->npos ? module + "." + *name : *name;
}

DeclaredType replaceType(std::string_view type, const std::map<std::string, DeclaredType, std::less<>>& bindings)
{
    type = trimType(type);
    if (const auto bound = bindings.find(type); bound != bindings.end())
        return bound->second;
    if (const auto application = typeApplication(type)) {
        auto result = std::string(application->name) + "<";
        for (std::size_t i = 0; i < application->arguments.size(); ++i)
            result += (i ? ", " : "") + std::string(typeName(replaceType(application->arguments[i], bindings)));
        return result + ">";
    }
    return typeFor(type);
}

void eventScope(const Block& block, Scope& names, bool& loop, bool& routine, const SheetSymbols& catalog)
{
    if (const auto* declaration = std::get_if<Routine>(&block.content)) {
        routine = true;
        if (!declaration->owner.empty() && declaration->role != Routine::Role::Constructor) {
            auto owner = declaration->owner;
            const auto record = std::ranges::find(catalog.records, owner, &Record::name);
            if (record != catalog.records.end() && !record->typeParameters.empty()) {
                owner += '<';
                for (std::size_t i = 0; i < record->typeParameters.size(); ++i)
                    owner += (i ? ", " : "") + record->typeParameters[i].name;
                owner += '>';
            }
            addVariable(names, {"self", std::move(owner)});
        }
        for (const auto& parameter : declaration->parameters)
            addVariable(names, parameter);
    } else if (std::holds_alternative<Defer>(block.content)) {
        loop = false;
        routine = false;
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

using CallResults = std::map<std::string_view, const DeclaredType*>;

void addLocal(const Block& block, Scope& names, const SheetSymbols& catalog, const CallResults& results)
{
    if (block.disabled)
        return;
    if (const auto* local = std::get_if<Local>(&block.content)) {
        addVariable(names, {local->declaration.name, local->declaration.type});
    } else if (const auto* call = std::get_if<Invoke>(&block.content);
               call && call->declareResult && !call->destination.empty()) {
        if (const auto resolved = results.find(block.id); resolved != results.end()) {
            if (*resolved->second != DeclaredType{Type::Void})
                addVariable(names, {call->destination, *resolved->second});
            return;
        }
        auto available = catalog;
        for (const auto& [name, variable] : names)
            available.variables.push_back(variable);
        if (const auto type = expressionType(call->target + "()", available); type && *type != DeclaredType{Type::Void})
            addVariable(names, {call->destination, *type});
    } else if (const auto* unwrap = std::get_if<Unwrap>(&block.content); unwrap && !unwrap->name.empty()) {
        auto available = catalog;
        for (const auto& [name, variable] : names)
            available.variables.push_back(variable);
        if (const auto type = expressionType(unwrap->value, available))
            if (const auto outcome = outcomeTypeName(typeName(*type)))
                addVariable(names, {unwrap->name, typeFor(outcome->value)});
    }
}

bool findScope(const Block& block, std::string_view id, Scope& names, bool& loop, bool& routine,
               const SheetSymbols& catalog, const CallResults& results, std::optional<DeclaredType>& matchType,
               std::optional<DeclaredType> subject = {})
{
    if (!isEvent(block))
        return block.id == id;
    auto scoped = names;
    bool inLoop = loop;
    bool inRoutine = routine;
    eventScope(block, scoped, inLoop, inRoutine, catalog);
    const auto* match = std::get_if<Match>(&block.content);
    const auto* arm = std::get_if<MatchArm>(&block.content);
    if (match) {
        SheetSymbols available = catalog;
        for (const auto& [name, item] : scoped)
            available.variables.push_back(item);
        subject = expressionType(match->subject, available);
    } else if (arm && subject && !arm->binding.empty()) {
        if (const auto type = casePayload(arm->pattern, *subject))
            addVariable(scoped, {arm->binding, *type});
    }
    if (block.id == id && (match || arm))
        matchType = subject;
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
        if (findScope(child, id, scoped, inLoop, inRoutine, catalog, results, matchType, match ? subject : std::nullopt))
            return keep();
        addLocal(child, scoped, catalog, results);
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
    case BlockKind::Constant: return Local{{"constant", Type::Integer, "0", true}};
    case BlockKind::Local: return Local{{"temporary", Type::Integer, "0"}};
    case BlockKind::Subscribe: return EventAction{EventOperation::Subscribe, "eventName", {}};
    case BlockKind::Unsubscribe: return EventAction{EventOperation::Unsubscribe, "eventName", {}};
    case BlockKind::Emit: return EventAction{EventOperation::Emit, "eventName", {}};
    case BlockKind::Start: return ApplicationStart{};
    case BlockKind::Scene: return Scene{"Scene"};
    case BlockKind::SceneEnter: return ScenePhase::Enter;
    case BlockKind::SceneUpdate: return ScenePhase::Update;
    case BlockKind::SceneDraw: return ScenePhase::Draw;
    case BlockKind::SceneSuspend: return ScenePhase::Suspend;
    case BlockKind::SceneResume: return ScenePhase::Resume;
    case BlockKind::SceneExit: return ScenePhase::Exit;
    case BlockKind::RunScenes: return RunScenes{};
    case BlockKind::GoToScene: return GoToScene{};
    case BlockKind::PushScene: return GoToScene{{}, {}, true};
    case BlockKind::PopScene: return PopScene{};
    case BlockKind::StopScenes: return StopScenes{};
    case BlockKind::StartSceneTimer: return SceneTimer{"timer", "1.0"};
    case BlockKind::CancelSceneTimer: return CancelSceneTimer{"timer"};
    case BlockKind::Print: return ConsolePrint{"\"\""};
    case BlockKind::If: return If{"true"};
    case BlockKind::SubEvent: return Compare{"0", Comparison::Equal, "0"};
    case BlockKind::Condition: return std::nullopt;
    case BlockKind::Match: return Match{""};
    case BlockKind::Case: return MatchArm{"_", {}};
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
    case BlockKind::Defer: return Defer{};
    case BlockKind::For: return ForRange{"1", "10", "1", "index"};
    case BlockKind::ForEach: return ForEach{"items", "item", "index"};
    case BlockKind::Break: return LoopControl::Break;
    case BlockKind::Continue: return LoopControl::Continue;
    case BlockKind::Group: return Group{"Group"};
    case BlockKind::Interface: return Interface{"NewInterface", {}};
    case BlockKind::Struct: return Record{"NewStruct", false, {{"value", Type::Integer}}};
    case BlockKind::ValueStruct: return Record{"NewValue", true, {{"value", Type::Integer}}};
    case BlockKind::Function: return Routine{"NewFunction", {}, Type::Void, {}};
    case BlockKind::Method: return Routine{"NewMethod", {}, Type::Void, {}};
    case BlockKind::Constructor: return Routine{"Create", {}, Type::Void, {}, Routine::Role::Constructor};
    case BlockKind::Property: return Routine{"Description", {}, Type::String, {}, Routine::Role::Property};
    case BlockKind::Test: return TestCase{"New test"};
    case BlockKind::AssertTrue: return Assertion{AssertionKind::True, "true", "", ""};
    case BlockKind::AssertFalse: return Assertion{AssertionKind::False, "false", "", ""};
    case BlockKind::AssertEqual: return Assertion{AssertionKind::Equal, "0", "0", ""};
    case BlockKind::AssertNear: return Assertion{AssertionKind::Near, "0.0", "0.0", "0.001"};
    case BlockKind::AssertHasValue: return Assertion{AssertionKind::HasValue, "maybeValue", "", ""};
    case BlockKind::AssertIsNone: return Assertion{AssertionKind::IsNone, "maybeValue", "", ""};
    case BlockKind::AssertIsOk: return Assertion{AssertionKind::IsOk, "result", "", ""};
    case BlockKind::AssertIsErr: return Assertion{AssertionKind::IsErr, "result", "", ""};
    case BlockKind::Return: return Return{};
    case BlockKind::Unwrap: return Unwrap{"value", "result"};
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

SheetSymbols symbolsAt(std::span<const Document> documents, std::string_view document, std::string_view selected,
                       std::span<const ResolvedCall> calls)
{
    SheetSymbols result;
    Scope variables;
    const auto active = std::ranges::find(documents, document, &Document::id);
    if (active == documents.end())
        return result;
    CallResults callResults;
    for (const auto& call : calls)
        if (call.location.documentId == document)
            callResults.emplace(call.location.blockId, &call.result);
    for (const auto& sheet : documents) {
        if (sheet.kind == SheetKind::Flow || sheet.kind == SheetKind::Scene)
            for (const auto& block : sheet.blocks)
                if (const auto* scene = std::get_if<Scene>(&block.content))
                    result.scenes.push_back(*scene);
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
                        field.type = importedType(field.type, sheet.module, copy.typeParameters);
                }
                result.records.push_back(std::move(copy));
            } else if (const auto* contract = std::get_if<Interface>(&block.content); contract && (sameModule || block.exported)) {
                auto copy = *contract;
                if (!sameModule)
                    copy.name = sheet.module + "." + copy.name;
                result.interfaces.push_back(std::move(copy));
            } else if (const auto* enumeration = std::get_if<Enum>(&block.content); enumeration && (sameModule || block.exported)) {
                auto copy = *enumeration;
                if (!sameModule)
                    copy.name = sheet.module + "." + copy.name;
                result.enums.push_back(std::move(copy));
            } else if (const auto* routine = std::get_if<Routine>(&block.content);
                       routine && (sameModule || block.exported || exportedOwner(routine->owner))) {
                auto signature = *routine;
                if (!sameModule) {
                    auto typeParameters = signature.typeParameters;
                    for (const auto& candidate : sheet.blocks)
                        if (const auto* record = std::get_if<Record>(&candidate.content); record && record->name == signature.owner) {
                            typeParameters.insert(typeParameters.end(), record->typeParameters.begin(), record->typeParameters.end());
                            break;
                        }
                    if (signature.owner.empty())
                        signature.name = sheet.module + "." + signature.name;
                    else
                        signature.owner = sheet.module + "." + signature.owner;
                    signature.result = importedType(signature.result, sheet.module, typeParameters);
                    for (auto& parameter : signature.parameters)
                        parameter.type = importedType(parameter.type, sheet.module, typeParameters);
                }
                result.routines.push_back({std::move(signature), sheet.id, block.id, sameModule ? std::string{} : sheet.module});
            }
        }
    }
    if (!selected.empty()) {
        const auto contains = [&](const auto& self, const Block& root) -> bool {
            return root.id == selected || std::ranges::any_of(root.children, [&](const Block& child) {
                return self(self, child);
            }) || std::ranges::any_of(root.conditions, [&](const Block& condition) { return condition.id == selected; });
        };
        for (const auto& block : active->blocks) {
            if (!contains(contains, block))
                continue;
            result.inApplication = std::holds_alternative<ApplicationStart>(block.content);
            const auto* scene = std::get_if<Scene>(&block.content);
            if (!scene)
                break;
            if (scene->result != DeclaredType{Type::Void})
                result.sceneResult = scene->result;
            addVariable(variables, {"deltaTime", Type::F64});
            for (const auto& parameter : scene->parameters)
                addVariable(variables, parameter);
            const auto collect = [&](const auto& self, const Block& entry) -> void {
                if (const auto* timer = std::get_if<SceneTimer>(&entry.content))
                    addVariable(variables, {timer->name, std::string("SceneTimer")});
                for (const auto& child : entry.children)
                    self(self, child);
            };
            collect(collect, block);
            const auto phase = std::ranges::find_if(block.children, [&](const Block& entry) { return contains(contains, entry); });
            if (phase == block.children.end())
                break;
            result.scenePhase = std::get<ScenePhase>(phase->content);
            if (*result.scenePhase != ScenePhase::Enter) {
                const auto enter = std::ranges::find_if(block.children, [](const Block& entry) {
                    return std::get<ScenePhase>(entry.content) == ScenePhase::Enter && !entry.disabled;
                });
                if (enter != block.children.end())
                    for (const auto& child : enter->children)
                        addLocal(child, variables, result, callResults);
            }
            break;
        }
        for (const auto& block : active->blocks)
            if (findScope(block, selected, variables, result.inLoop, result.inRoutine, result, callResults, result.matchType))
                break;
    }
    for (const auto& [name, item] : variables) {
        result.variables.push_back(item);
        if (const auto outcome = outcomeTypeName(typeName(item.type))) {
            result.variables.push_back({name + (outcome->error.empty() ? ".HasValue" : ".IsOk"), Type::Boolean});
            result.variables.push_back({name + ".Value", typeFor(outcome->value)});
            if (!outcome->error.empty())
                result.variables.push_back({name + ".Error", typeFor(outcome->error)});
        }
        if (const auto record = recordForType(result, typeName(item.type))) {
            for (const auto& field : record->fields)
                result.variables.push_back({name + "." + field.name, field.type});
            for (const auto& entry : result.routines)
                if (entry.signature.owner == record->name && entry.signature.role == Routine::Role::Property)
                    result.variables.push_back({name + "." + entry.signature.name, entry.signature.result});
        }
    }
    return result;
}

std::optional<Record> recordForType(const SheetSymbols& symbols, std::string_view name)
{
    if (symbols.scenePhase && name == "SceneTimer")
        return Record{"SceneTimer", true, {{"Remaining", Type::F64}, {"Interval", Type::F64}, {"Elapsed", Type::Boolean}}};
    const auto application = typeApplication(name);
    const auto base = std::ranges::find(symbols.records, application ? application->name : name, &Record::name);
    if (base == symbols.records.end())
        return std::nullopt;
    if (!application)
        return base->typeParameters.empty() ? std::optional(*base) : std::nullopt;
    if (application->arguments.size() != base->typeParameters.size())
        return std::nullopt;
    std::map<std::string, DeclaredType, std::less<>> bindings;
    for (std::size_t i = 0; i < base->typeParameters.size(); ++i)
        bindings.emplace(base->typeParameters[i].name, typeFor(application->arguments[i]));
    Record specialized = *base;
    specialized.name = std::string(name);
    specialized.typeParameters.clear();
    for (auto& field : specialized.fields)
        field.type = replaceType(typeName(field.type), bindings);
    return specialized;
}

QString typeParameterSuffix(std::span<const TypeParameter> parameters)
{
    QStringList names;
    for (const auto& parameter : parameters)
        names.push_back(QString::fromStdString(parameter.name + (parameter.constraint.empty() ? "" : ": " + parameter.constraint)));
    return names.isEmpty() ? QString{} : QStringLiteral("<%1>").arg(names.join(", "));
}

QString callableSignature(const Callable& callable)
{
    QStringList parameters;
    for (const auto& parameter : callable.signature.parameters)
        parameters.push_back(QStringLiteral("%1: %2").arg(QString::fromStdString(parameter.name),
            QString::fromUtf8(typeName(parameter.type))));
    return QStringLiteral("%1%2(%3) → %4").arg(QString::fromStdString(callable.target),
        typeParameterSuffix(callable.signature.typeParameters), parameters.join(", "),
        QString::fromUtf8(typeName(callable.signature.result)));
}

std::optional<DeclaredType> expressionType(std::string_view expression, const SheetSymbols& symbols)
{
    const auto parsed = parseExpression(expression);
    if (!parsed)
        return std::nullopt;
    const auto infer = [&](const auto& self, const Syntax& node) -> std::optional<DeclaredType> {
        if (node.kind == SyntaxKind::Call) {
            const auto& targetNode = node.children.front();
            const auto name = syntaxName(targetNode);
            if (name == "Enum.TryParse" && targetNode.typeArguments.size() == 1) {
                const auto enumType = targetNode.typeArguments.front();
                if (std::ranges::find(symbols.enums, enumType, &Enum::name) != symbols.enums.end())
                    return "Optional<" + std::string(enumType) + ">";
            }
            if (name.starts_with("TryConvert.")) {
                const auto target = builtinType(std::string_view(name).substr(11));
                if (target && isNumeric(*target))
                    return "Optional<" + std::string(typeName(*target)) + ">";
            }
            if (const auto builtin = std::ranges::find(builtins, name, &Builtin::name); builtin != std::end(builtins))
                return typeFor(builtin->result);
            for (const auto& call : callableTargets(symbols))
                if (call.target == name)
                    return call.signature.result;
            if (const auto numeric = builtinType(name); numeric && isNumeric(*numeric))
                return *numeric;
            if (std::ranges::find(symbols.records, name, &Record::name) != symbols.records.end())
                return name;
        }
        const auto name = syntaxName(node);
        if (const auto var = std::ranges::find(symbols.variables, name, &Parameter::name); var != symbols.variables.end())
            return var->type;
        if (node.kind == SyntaxKind::Member) {
            const auto owner = syntaxName(node.children.front());
            if (std::ranges::find(symbols.enums, owner, &Enum::name) != symbols.enums.end())
                return owner;
            if (const auto parent = self(self, node.children.front())) {
                if (const auto outcome = outcomeTypeName(typeName(*parent))) {
                    if (node.text == "Value") return typeFor(outcome->value);
                    if (node.text == "Error" && !outcome->error.empty()) return typeFor(outcome->error);
                    if (node.text == "HasValue" || node.text == "IsOk") return Type::Boolean;
                }
                if (const auto record = recordForType(symbols, typeName(*parent)))
                    if (const auto field = std::ranges::find(record->fields, node.text, &Parameter::name); field != record->fields.end())
                        return field->type;
            }
        }
        if (node.kind == SyntaxKind::String || node.kind == SyntaxKind::Interpolation) return Type::String;
        if (node.kind == SyntaxKind::Boolean) return Type::Boolean;
        if (node.kind == SyntaxKind::Character) return Type::Character;
        if (node.kind == SyntaxKind::Integer) return Type::Integer;
        if (node.kind == SyntaxKind::Decimal) return Type::F64;
        return std::nullopt;
    };
    return infer(infer, *parsed);
}

bool openMatchType(const DeclaredType& type)
{
    const auto builtin = builtinType(typeName(type));
    return builtin && (*builtin == Type::String || isNumeric(*builtin));
}

QStringList matchPatterns(const SheetSymbols& symbols)
{
    if (!symbols.matchType)
        return {"Some", "None", "Ok", "Err", "_"};
    const auto name = typeName(*symbols.matchType);
    if (openMatchType(*symbols.matchType))
        return name == "string" ? QStringList{QStringLiteral("\"name\""), "_"} : QStringList{"0", "_"};
    if (const auto outcome = outcomeTypeName(name))
        return outcome->error.empty() ? QStringList{"Some", "None", "_"} : QStringList{"Ok", "Err", "_"};
    QStringList result;
    if (const auto declaration = std::ranges::find(symbols.enums, name, &Enum::name); declaration != symbols.enums.end())
        for (const auto& member : declaration->members)
            result.push_back(QString::fromStdString(member == "_" ? declaration->name + "._" : member));
    result.push_back("_");
    return result;
}

std::optional<DeclaredType> casePayload(std::string_view pattern, const DeclaredType& subject)
{
    if (const auto outcome = outcomeTypeName(typeName(subject))) {
        if (outcome->error.empty() ? pattern == "Some" : pattern == "Ok")
            return typeFor(outcome->value);
        if (pattern == "Err" && !outcome->error.empty())
            return typeFor(outcome->error);
    }
    return std::nullopt;
}

std::vector<Callable> callableTargets(const SheetSymbols& symbols)
{
    std::vector<Callable> result;
    for (const auto& [routine, document, block, library] : symbols.routines) {
        if (routine.role == Routine::Role::Property)
            continue;
        if (routine.role == Routine::Role::Constructor) {
            result.push_back({routine.owner + "." + routine.name, routine, document, block, library});
        } else if (routine.owner.empty()) {
            result.push_back({routine.name, routine, document, block, library});
        } else {
            for (const auto& variable : symbols.variables) {
                const auto type = typeName(variable.type);
                if (type == routine.owner) {
                    result.push_back({variable.name + "." + routine.name, routine, document, block, library});
                } else if (const auto application = typeApplication(type); application && application->name == routine.owner) {
                    const auto owner = std::ranges::find(symbols.records, routine.owner, &Record::name);
                    if (owner == symbols.records.end() || owner->typeParameters.size() != application->arguments.size())
                        continue;
                    std::map<std::string, DeclaredType, std::less<>> bindings;
                    for (std::size_t i = 0; i < owner->typeParameters.size(); ++i)
                        bindings.emplace(owner->typeParameters[i].name, typeFor(application->arguments[i]));
                    auto signature = routine;
                    signature.result = replaceType(typeName(signature.result), bindings);
                    for (auto& parameter : signature.parameters)
                        parameter.type = replaceType(typeName(parameter.type), bindings);
                    result.push_back({variable.name + "." + routine.name, std::move(signature), document, block, library});
                }
            }
        }
    }
    return result;
}

Callable builtinCallable(const Builtin& builtin)
{
    Routine routine{std::string(builtin.name), {}, typeFor(builtin.result), {}};
    for (const auto& argument : builtin.arguments())
        routine.parameters.push_back({std::string(argument.name), argument.declaredType(),
            argument.initializer.empty() ? std::nullopt : std::optional(std::string(argument.initializer))});
    return {routine.name, std::move(routine)};
}

const char* eventActionName(EventOperation operation)
{
    switch (operation) {
    case EventOperation::Subscribe: return QT_TRANSLATE_NOOP("FlowEvent", "Subscribe");
    case EventOperation::Unsubscribe: return QT_TRANSLATE_NOOP("FlowEvent", "Unsubscribe");
    case EventOperation::Emit: return QT_TRANSLATE_NOOP("FlowEvent", "Emit");
    }
    return "";
}

Icon callableIcon(std::string_view name)
{
    if (name.starts_with("Console.")) return Icon::Print;
    if (name.starts_with("Text.")) return Icon::Text;
    if (name.starts_with("Math.")) return Icon::Number;
    if (name.starts_with("Convert.")) return Icon::Convert;
    if (name.starts_with("Json.")) return Icon::Json;
    if (name.starts_with("Path.")) return Icon::Folder;
    if (name.starts_with("File.Write")) return Icon::Save;
    if (name.starts_with("Save.")) return Icon::Save;
    if (name.starts_with("File.")) return Icon::File;
    return Icon::Function;
}

Invoke callBlock(const Callable& callable)
{
    Invoke result{callable.target, {}};
    for (const auto& parameter : callable.signature.parameters)
        result.arguments.emplace_back(parameter.initializer.value_or(std::string(defaultValue(parameter.type))));
    while (!result.arguments.empty() && callable.signature.parameters[result.arguments.size() - 1].initializer)
        result.arguments.pop_back();
    return result;
}

static bool editInterface(QWidget* parent, Interface& interface)
{
    StudioDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Interface"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* name = new QLineEdit(QString::fromStdString(interface.name), &dialog);
    name->setObjectName("definitionName");
    form->addRow(QObject::tr("Name"), name);
    layout->addLayout(form);
    auto* members = new QTableWidget(0, 4, &dialog);
    members->setObjectName("interfaceMembers");
    members->setHorizontalHeaderLabels({QObject::tr("Kind"), QObject::tr("Name"),
        QObject::tr("Parameters (name: type)"), QObject::tr("Return type")});
    members->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    members->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(members, 1);
    const auto add = [members](const ContractMember& member) {
        const int row = members->rowCount();
        members->insertRow(row);
        auto* kind = new QComboBox(members);
        kind->addItems({QObject::tr("Method"), QObject::tr("Property")});
        kind->setCurrentIndex(member.property ? 1 : 0);
        members->setCellWidget(row, 0, kind);
        members->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(member.name)));
        QStringList parameters;
        for (const auto& parameter : member.parameters)
            parameters.push_back(QStringLiteral("%1: %2").arg(QString::fromStdString(parameter.name),
                QString::fromUtf8(typeName(parameter.type))));
        members->setItem(row, 2, new QTableWidgetItem(parameters.join(", ")));
        members->setItem(row, 3, new QTableWidgetItem(QString::fromUtf8(typeName(member.result))));
    };
    for (const auto& member : interface.members)
        add(member);
    auto* tools = new QHBoxLayout;
    auto* more = new QPushButton(QObject::tr("Add Member"), &dialog);
    auto* remove = new QPushButton(QObject::tr("Remove Selected"), &dialog);
    tools->addWidget(more);
    tools->addWidget(remove);
    tools->addStretch();
    layout->addLayout(tools);
    QObject::connect(more, &QPushButton::clicked, &dialog, [&] {
        add({});
        members->editItem(members->item(members->rowCount() - 1, 1));
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [members] {
        if (members->currentRow() >= 0)
            members->removeRow(members->currentRow());
    });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto parse = [&]() -> std::optional<Interface> {
            Interface edited{name->text().trimmed().toStdString(), {}};
            if (!validIdentifier(edited.name))
                return std::nullopt;
            for (int row = 0; row < members->rowCount(); ++row) {
                auto member = members->item(row, 1)->text().trimmed().toStdString();
                const auto type = members->item(row, 3)->text().trimmed();
                const auto property = static_cast<QComboBox*>(members->cellWidget(row, 0))->currentIndex() == 1;
                const auto parameters = members->item(row, 2)->text().trimmed().toStdString();
                if (!validIdentifier(member) || type.isEmpty() || (property && (!parameters.empty() || type == "void")))
                    return std::nullopt;
                ContractMember signature{std::move(member), {}, declared(type), property};
                if (!parameters.empty()) {
                    const auto wrapped = "Parameters<" + parameters + ">";
                    const auto list = typeApplication(wrapped);
                    if (!list)
                        return std::nullopt;
                    for (const auto value : list->arguments) {
                        const auto separator = value.find(':');
                        if (separator == value.npos)
                            return std::nullopt;
                        const auto parameter = trimType(value.substr(0, separator));
                        const auto declaredType = trimType(value.substr(separator + 1));
                        if (!validIdentifier(parameter) || declaredType.empty())
                            return std::nullopt;
                        signature.parameters.push_back({std::string(parameter), typeFor(declaredType)});
                    }
                }
                edited.members.push_back(std::move(signature));
            }
            return edited;
        };
        if (auto edited = parse()) {
            interface = std::move(*edited);
            dialog.accept();
        } else {
            QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Enter valid member names and types. Use name: type for each parameter."));
        }
    });
    dialog.resize(QSize(720, 420).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
    return dialog.exec() == QDialog::Accepted;
}

std::optional<BlockContent> editDefinition(QWidget* parent, BlockContent content, const SheetSymbols& symbols,
                                           bool selectOwner)
{
    if (auto* contract = std::get_if<Interface>(&content))
        return editInterface(parent, *contract) ? std::optional<BlockContent>(std::move(content)) : std::nullopt;
    auto* record = std::get_if<Record>(&content);
    auto* routine = std::get_if<Routine>(&content);
    auto* enumeration = std::get_if<Enum>(&content);
    auto* scene = std::get_if<Scene>(&content);
    if (!record && !routine && !enumeration && !scene)
        return content;

    StudioDialog dialog(parent);
    const bool constructor = routine && routine->role == Routine::Role::Constructor;
    const bool property = routine && routine->role == Routine::Role::Property;
    dialog.setWindowTitle(scene ? QObject::tr("Scene Entry Parameters") : constructor ? QObject::tr("Constructor") : property ? QObject::tr("Computed Property") :
        enumeration ? QObject::tr("Enum") : record ? (record->byValue ? QObject::tr("Value Struct") : QObject::tr("Struct")) :
        (selectOwner || !routine->owner.empty() ? QObject::tr("Method") : QObject::tr("Function")));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* name = new QLineEdit(QString::fromStdString(scene ? scene->name : record ? record->name : enumeration ? enumeration->name : routine->name), &dialog);
    name->setReadOnly(scene != nullptr);
    name->setObjectName("definitionName");
    form->addRow(QObject::tr("Name"), name);
    name->selectAll();
    auto* generic = new QLineEdit(&dialog);
    generic->setObjectName("definitionTypeParameters");
    generic->setPlaceholderText(QObject::tr("T or T: InterfaceName"));
    if (record || (routine && routine->role == Routine::Role::Ordinary)) {
        const auto suffix = typeParameterSuffix(record ? std::span(record->typeParameters) : std::span(routine->typeParameters));
        generic->setText(suffix.isEmpty() ? QString{} : suffix.sliced(1, suffix.size() - 2));
        form->addRow(QObject::tr("Type parameters"), generic);
    } else {
        generic->hide();
    }
    auto* contracts = new QLineEdit(&dialog);
    contracts->setObjectName("definitionInterfaces");
    if (record) {
        QStringList names;
        for (const auto& contract : record->interfaces)
            names.push_back(QString::fromStdString(contract));
        contracts->setText(names.join(", "));
        QStringList available;
        for (const auto& contract : symbols.interfaces)
            available.push_back(QString::fromStdString(contract.name));
        contracts->setToolTip(available.join(", "));
        form->addRow(QObject::tr("Implements"), contracts);
    } else {
        contracts->hide();
    }
    auto* owner = new QComboBox(&dialog);
    auto* result = new QComboBox(&dialog);
    if (scene) {
        owner->hide();
        result->setObjectName("sceneResultType");
        result->setEditable(true);
        result->setInsertPolicy(QComboBox::NoInsert);
        addTypes(*result, symbols, true);
        result->setCurrentText(QString::fromUtf8(typeName(scene->result)));
        form->addRow(QObject::tr("Result type"), result);
    } else if (routine) {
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
        addTypes(*result, symbols, !property);
        result->setCurrentText(QString::fromUtf8(typeName(routine->result)));
        if (!constructor)
            form->addRow(QObject::tr("Return type"), result);
        else
            result->hide();
    } else {
        owner->hide();
        result->hide();
    }
    auto* fields = new QTableWidget(0, enumeration ? 2 : 3, &dialog);
    fields->setObjectName("definitionFields");
    fields->setHorizontalHeaderLabels(enumeration ? QStringList{QObject::tr("Member"), QObject::tr("Value (optional)")} :
        QStringList{record ? QObject::tr("Field") : QObject::tr("Parameter"), QObject::tr("Type"), QObject::tr("Default expression")});
    auto* header = fields->horizontalHeader();
    header->setSectionResizeMode(enumeration ? QHeaderView::Stretch : QHeaderView::Interactive);
    if (!enumeration) {
        fields->setColumnWidth(0, 155);
        fields->setColumnWidth(1, 165);
        header->setStretchLastSection(true);
    }
    fields->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(fields);
    const auto add = [&](const Parameter& field) {
        const int row = fields->rowCount();
        fields->insertRow(row);
        fields->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(field.name)));
        if (enumeration) {
            fields->setItem(row, 1, new QTableWidgetItem(field.initializer ? QString::fromStdString(*field.initializer) : QString{}));
            return;
        }
        auto* type = new QComboBox(fields);
        type->setEditable(true);
        addTypes(*type, symbols);
        type->setCurrentText(QString::fromUtf8(typeName(field.type)));
        fields->setCellWidget(row, 1, type);
        fields->setItem(row, 2, new QTableWidgetItem(field.initializer ? QString::fromStdString(*field.initializer) : QString{}));
    };
    if (enumeration) {
        for (std::size_t i = 0; i < enumeration->members.size(); ++i) {
            const auto value = enumeration->values.empty() ? std::nullopt : enumeration->values[i];
            add({enumeration->members[i], Type::Void, value ? std::optional(std::to_string(*value)) : std::nullopt});
        }
    } else {
        for (const auto& field : scene ? scene->parameters : record ? record->fields : routine->parameters)
            add(field);
    }
    auto* addField = new QPushButton(enumeration ? QObject::tr("Add Member") : record ? QObject::tr("Add Field") : QObject::tr("Add Parameter"), &dialog);
    auto* remove = new QPushButton(QObject::tr("Remove Selected"), &dialog);
    auto* edits = new QHBoxLayout;
    edits->addWidget(addField);
    edits->addWidget(remove);
    edits->addStretch();
    layout->addLayout(edits);
    if (property) {
        fields->hide();
        addField->hide();
        remove->hide();
    }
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
        std::vector<std::optional<std::int64_t>> values;
        for (int row = 0; row < fields->rowCount(); ++row) {
            const auto field = fields->item(row, 0)->text().trimmed().toStdString();
            const auto* editor = qobject_cast<QComboBox*>(fields->cellWidget(row, 1));
            const auto type = editor ? editor->currentText().trimmed() : QString{};
            if (!validIdentifier(field) || (!enumeration && type.isEmpty()) || !names.insert(field).second) {
                QMessageBox::warning(&dialog, dialog.windowTitle(), enumeration ? QObject::tr("Enter a distinct name in each row.") : QObject::tr("Enter a distinct name and type in each row."));
                return;
            }
            if (enumeration) {
                const auto value = fields->item(row, 1)->text().trimmed();
                bool ok = false;
                const auto number = value.toLongLong(&ok);
                if (!value.isEmpty() && !ok) {
                    QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Enter a signed 64-bit integer or leave the value blank."));
                    return;
                }
                members.push_back(field);
                values.push_back(ok ? std::optional<std::int64_t>(number) : std::nullopt);
            } else {
                const auto initializer = fields->item(row, 2)->text().trimmed();
                parameters.push_back({field, declared(type), initializer.isEmpty() ? std::nullopt :
                    std::optional(initializer.toStdString())});
            }
        }
        if (!validIdentifier(identifier) || (routine && selectOwner && owner->currentText().isEmpty())) {
            QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Enter a valid name and choose the owning struct for a method."));
            return;
        }
        if (enumeration && members.empty()) {
            QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Add at least one enum member."));
            return;
        }
        std::vector<TypeParameter> typeParameters;
        std::set<std::string> distinct;
        for (const auto& item : generic->text().split(',', Qt::SkipEmptyParts)) {
            const auto name = item.section(':', 0, 0).trimmed().toStdString();
            const auto constraint = item.section(':', 1).trimmed().toStdString();
            if (!validIdentifier(name) || !distinct.insert(name).second) {
                QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Use distinct type parameter names."));
                return;
            }
            typeParameters.push_back({name, constraint});
        }
        std::vector<std::string> interfaces;
        for (const auto& entry : contracts->text().split(',', Qt::SkipEmptyParts)) {
            const auto name = entry.trimmed().toStdString();
            if (!name.empty())
                interfaces.push_back(name);
        }
        if (enumeration) {
            if (std::ranges::none_of(values, [](const auto& value) { return value.has_value(); }))
                values.clear();
            *enumeration = Enum{identifier, std::move(members), std::move(values)};
        } else if (record)
            *record = Record{identifier, record->byValue, std::move(parameters), std::move(typeParameters), std::move(interfaces)};
        else if (scene) {
            scene->parameters = std::move(parameters);
            scene->result = declared(result->currentText());
        } else {
            for (auto& parameter : parameters) {
                const auto original = std::ranges::find(routine->parameters, parameter.name, &Parameter::name);
                if (original != routine->parameters.end() && original->type == parameter.type)
                    parameter.assetKind = original->assetKind;
            }
            routine->name = identifier;
            routine->owner = owner->currentText().toStdString();
            routine->result = declared(constructor ? owner->currentText() : result->currentText());
            routine->parameters = std::move(parameters);
            routine->typeParameters = std::move(typeParameters);
        }
        dialog.accept();
    });
    const auto available = dialog.screen()->availableGeometry().size() * 0.9;
    const QSize preferred = property ? QSize(460, dialog.sizeHint().height()) :
        enumeration ? QSize(520, 370) : QSize(690, 410);
    dialog.resize(preferred.boundedTo(available));
    return dialog.exec() == QDialog::Accepted ? std::optional<BlockContent>(std::move(content)) : std::nullopt;
}

} // namespace flow::studio
