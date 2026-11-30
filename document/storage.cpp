#include "document/storage.h"

#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <optional>

namespace flow::storage {
namespace {

constexpr int conditionalSheetVersion = 2;
constexpr int typedSheetVersion = 3;

bool hasAdditionalConditions(const Block& block)
{
    return !block.conditions.empty() || std::ranges::any_of(block.children, hasAdditionalConditions);
}

bool requiresTypedSheet(const Block& block)
{
    if (block.content.index() > BlockContent{SetGlobal{}}.index())
        return true;
    if (const auto* global = std::get_if<Global>(&block.content)) {
        const auto* builtin = std::get_if<Type>(&global->type);
        if (!builtin || *builtin > Type::Boolean)
            return true;
    }
    return std::ranges::any_of(block.children, [](const Block& child) {
        return std::holds_alternative<Comment>(child.content) || requiresTypedSheet(child);
    });
}

std::expected<QJsonObject, QString> readObject(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::unexpected(file.errorString());
    QJsonParseError error;
    const auto json = QJsonDocument::fromJson(file.readAll(), &error);
    if (file.error() != QFileDevice::NoError)
        return std::unexpected(file.errorString());
    if (error.error != QJsonParseError::NoError)
        return std::unexpected(error.errorString());
    if (!json.isObject())
        return std::unexpected(QStringLiteral("The file must contain a JSON object."));
    return json.object();
}

bool hasHeader(const QJsonObject& object, const QString& format, int version = schemaVersion)
{
    return object["format"].toString() == format &&
           object["version"].toDouble() == version && object["id"].isString();
}

QString text(std::string_view value)
{
    return QString::fromUtf8(value);
}

QJsonArray stringList(const std::vector<std::string>& values)
{
    QJsonArray list;
    for (const auto& value : values)
        list.append(text(value));
    return list;
}

bool readStrings(const QJsonValue& value, std::vector<std::string>& result)
{
    if (value.isUndefined())
        return true;
    if (!value.isArray())
        return false;
    for (const auto& item : value.toArray()) {
        if (!item.isString() || item.toString().isEmpty() || item.toString().contains(QChar(u'\0')))
            return false;
        result.push_back(item.toString().toStdString());
    }
    return true;
}

QJsonArray encodeParameters(const std::vector<Parameter>& parameters)
{
    QJsonArray result;
    for (const auto& item : parameters)
        result.append(QJsonObject{{"name", text(item.name)}, {"type", text(typeName(item.type))}});
    return result;
}

void encodeVariable(QJsonObject& object, const Global& variable)
{
    object["name"] = text(variable.name);
    object["type"] = text(typeName(variable.type));
    object["initializer"] = text(variable.initializer);
}

QJsonObject encodeBlock(const Block& block)
{
    QJsonObject result{{"id", text(block.id)}};
    if (block.exported)
        result["exported"] = true;
    if (block.disabled)
        result["disabled"] = true;
    if (block.inverted)
        result["inverted"] = true;
    if (!block.description.empty())
        result["description"] = text(block.description);
    if (!block.notes.empty())
        result["notes"] = text(block.notes);
    if (const auto* item = std::get_if<Comment>(&block.content)) {
        result["kind"] = "comment";
        result["text"] = text(item->text);
    } else if (const auto* item = std::get_if<Global>(&block.content)) {
        result["kind"] = "global";
        encodeVariable(result, *item);
    } else if (const auto* item = std::get_if<Local>(&block.content)) {
        result["kind"] = "local";
        encodeVariable(result, item->declaration);
    } else if (const auto* item = std::get_if<ConsolePrint>(&block.content)) {
        result["kind"] = "consolePrint";
        result["argument"] = text(item->argument);
    } else if (const auto* item = std::get_if<ElseIf>(&block.content)) {
        result["kind"] = "elseIf";
        result["test"] = text(item->test);
    } else if (std::holds_alternative<Else>(block.content)) {
        result["kind"] = "else";
    } else if (const auto* item = std::get_if<SetGlobal>(&block.content)) {
        result["kind"] = "setGlobal";
        result["name"] = text(item->name);
        result["value"] = text(item->value);
    } else if (const auto* item = std::get_if<SetVariable>(&block.content)) {
        result["kind"] = "setVariable";
        result["target"] = text(item->target);
        result["value"] = text(item->value);
        result["operation"] = text(assignmentName(item->operation));
    } else if (const auto* item = std::get_if<Compare>(&block.content)) {
        result["kind"] = "compare";
        result["left"] = text(item->left);
        result["operator"] = text(comparisonName(item->operation));
        result["right"] = text(item->right);
    } else if (const auto* item = std::get_if<Repeat>(&block.content)) {
        result["kind"] = "repeat";
        result["count"] = text(item->count);
        result["index"] = text(item->index);
    } else if (const auto* item = std::get_if<ForRange>(&block.content)) {
        result["kind"] = "for";
        result["start"] = text(item->start);
        result["end"] = text(item->end);
        result["step"] = text(item->step);
        result["index"] = text(item->index);
    } else if (const auto* item = std::get_if<While>(&block.content)) {
        result["kind"] = "while";
        result["test"] = text(item->test);
    } else if (const auto* item = std::get_if<Group>(&block.content)) {
        result["kind"] = "group";
        result["name"] = text(item->name);
    } else if (const auto* item = std::get_if<LoopControl>(&block.content)) {
        result["kind"] = *item == LoopControl::Break ? "break" : "continue";
    } else if (const auto* item = std::get_if<Record>(&block.content)) {
        result["kind"] = item->byValue ? "valueStruct" : "struct";
        result["name"] = text(item->name);
        result["fields"] = encodeParameters(item->fields);
    } else if (const auto* item = std::get_if<Routine>(&block.content)) {
        result["kind"] = "routine";
        result["name"] = text(item->name);
        result["owner"] = text(item->owner);
        result["result"] = text(typeName(item->result));
        result["parameters"] = encodeParameters(item->parameters);
    } else if (const auto* item = std::get_if<Invoke>(&block.content)) {
        result["kind"] = "invoke";
        result["target"] = text(item->target);
        QJsonArray arguments;
        for (const auto& argument : item->arguments)
            arguments.append(text(argument));
        result["arguments"] = arguments;
        if (!item->destination.empty())
            result["destination"] = text(item->destination);
    } else if (const auto* item = std::get_if<Return>(&block.content)) {
        result["kind"] = "return";
        result["value"] = text(item->value);
    } else if (const auto* item = std::get_if<Enum>(&block.content)) {
        result["kind"] = "enum";
        result["name"] = text(item->name);
        QJsonArray members;
        for (const auto& member : item->members)
            members.append(text(member));
        result["members"] = members;
    } else if (const auto* item = std::get_if<ForEach>(&block.content)) {
        result["kind"] = "forEach";
        result["collection"] = text(item->collection);
        result["item"] = text(item->item);
        result["index"] = text(item->index);
    } else if (const auto* item = std::get_if<CollectionUpdate>(&block.content)) {
        result["kind"] = "collectionUpdate";
        result["operation"] = text(collectionOperationName(item->operation));
        result["collection"] = text(item->collection);
        result["index"] = text(item->index);
        result["value"] = text(item->value);
    } else {
        result["kind"] = "applicationStart";
    }
    if (isEvent(block)) {
        QJsonArray actions;
        for (const auto& child : block.children)
            actions.append(encodeBlock(child));
        result["actions"] = actions;
        if (!block.conditions.empty()) {
            QJsonArray conditions;
            for (const auto& condition : block.conditions)
                conditions.append(encodeBlock(condition));
            result["conditions"] = conditions;
        }
    }
    return result;
}

std::optional<DeclaredType> decodeType(const QJsonValue& value, int version)
{
    if (!value.isString())
        return std::nullopt;
    auto name = value.toString().toStdString();
    if (const auto builtin = builtinType(name)) {
        if (version >= typedSheetVersion || *builtin <= Type::Boolean)
            return DeclaredType{*builtin};
    } else if (version >= typedSheetVersion && !name.empty()) {
        return DeclaredType{std::move(name)};
    }
    return std::nullopt;
}

std::optional<std::vector<Parameter>> decodeParameters(const QJsonValue& value)
{
    if (!value.isArray())
        return std::nullopt;
    std::vector<Parameter> result;
    for (const auto& item : value.toArray()) {
        if (!item.isObject())
            return std::nullopt;
        const auto fields = item.toObject();
        auto type = decodeType(fields["type"], typedSheetVersion);
        if (!type || !fields["name"].isString())
            return std::nullopt;
        result.push_back({fields["name"].toString().toStdString(), std::move(*type)});
    }
    return result;
}

std::optional<BlockContent> decodeContent(const QJsonObject& object, int version)
{
    const auto kind = object["kind"].toString();
    const auto string = [&object](const char* key) { return object[key].toString().toStdString(); };
    if (kind == "applicationStart")
        return ApplicationStart{};
    if (kind == "comment" && object["text"].isString())
        return Comment{string("text")};
    if ((kind == "global" || (kind == "local" && version >= typedSheetVersion)) &&
        object["name"].isString() && object["initializer"].isString()) {
        if (auto type = decodeType(object["type"], version)) {
            Global variable{string("name"), std::move(*type), string("initializer")};
            if (kind == "local")
                return Local{std::move(variable)};
            return variable;
        }
    }
    if (kind == "consolePrint" && object["argument"].isString())
        return ConsolePrint{string("argument")};
    if (kind == "setGlobal" && object["name"].isString() && object["value"].isString())
        return SetGlobal{string("name"), string("value")};
    if (kind == "compare" && object["left"].isString() && object["right"].isString()) {
        const auto selected = string("operator");
        for (auto operation : {Comparison::Equal, Comparison::NotEqual, Comparison::Less,
            Comparison::LessEqual, Comparison::Greater, Comparison::GreaterEqual}) {
            if (selected == comparisonName(operation))
                return Compare{string("left"), operation, string("right")};
        }
    }
    if (version < typedSheetVersion)
        return std::nullopt;
    if (kind == "setVariable" && object["target"].isString() && object["value"].isString()) {
        const auto selected = string("operation");
        for (auto operation : {AssignmentOperation::Set, AssignmentOperation::Increase, AssignmentOperation::Decrease,
            AssignmentOperation::Multiply, AssignmentOperation::Divide, AssignmentOperation::Toggle, AssignmentOperation::Reset}) {
            if (selected == assignmentName(operation))
                return SetVariable{string("target"), string("value"), operation};
        }
    }
    if (kind == "repeat" && object["count"].isString() && object["index"].isString())
        return Repeat{string("count"), string("index")};
    if (kind == "while" && object["test"].isString())
        return While{string("test")};
    if (kind == "group" && object["name"].isString())
        return Group{string("name")};
    if (kind == "break")
        return LoopControl::Break;
    if (kind == "continue")
        return LoopControl::Continue;
    if ((kind == "struct" || kind == "valueStruct") && object["name"].isString()) {
        if (auto fields = decodeParameters(object["fields"]))
            return Record{string("name"), kind == "valueStruct", std::move(*fields)};
    }
    if (kind == "routine" && object["name"].isString() && object["owner"].isString()) {
        auto parameters = decodeParameters(object["parameters"]);
        auto result = decodeType(object["result"], version);
        if (parameters && result)
            return Routine{string("name"), string("owner"), std::move(*result), std::move(*parameters)};
    }
    if (kind == "invoke" && object["target"].isString() && object["arguments"].isArray()) {
        Invoke call{string("target"), {}};
        call.destination = object["destination"].toString().toStdString();
        for (const auto& arg : object["arguments"].toArray()) {
            if (!arg.isString())
                return std::nullopt;
            call.arguments.push_back(arg.toString().toStdString());
        }
        return call;
    }
    if (kind == "return" && object["value"].isString())
        return Return{string("value")};
    if (kind == "enum" && object["name"].isString() && object["members"].isArray()) {
        Enum declaration{string("name"), {}};
        for (const auto& member : object["members"].toArray()) {
            if (!member.isString())
                return std::nullopt;
            declaration.members.push_back(member.toString().toStdString());
        }
        return declaration;
    }
    if (kind == "elseIf" && object["test"].isString())
        return ElseIf{object["test"].toString().toStdString()};
    if (kind == "else")
        return Else{};
    if (kind == "for" && object["start"].isString() && object["end"].isString() &&
        object["step"].isString() && object["index"].isString())
        return ForRange{string("start"), string("end"), string("step"), string("index")};
    if (kind == "forEach" && object["collection"].isString() && object["item"].isString() && object["index"].isString())
        return ForEach{string("collection"), string("item"), string("index")};
    if (kind == "collectionUpdate" && object["collection"].isString() && object["index"].isString() && object["value"].isString()) {
        const auto selected = string("operation");
        for (auto operation : {CollectionOperation::Append, CollectionOperation::Set, CollectionOperation::Remove, CollectionOperation::Clear, CollectionOperation::Push, CollectionOperation::Enqueue,
                               CollectionOperation::Pop, CollectionOperation::Dequeue})
            if (selected == collectionOperationName(operation))
                return CollectionUpdate{operation, string("collection"), string("index"), string("value")};
    }
    return std::nullopt;
}

std::expected<Block, QString> decodeBlock(const QJsonValue& value, int version)
{
    const auto object = value.toObject();
    auto id = object["id"].toString().toStdString();
    if (id.empty())
        return std::unexpected(QStringLiteral("A block is missing its ID."));
    auto content = decodeContent(object, version);
    if (!content)
        return std::unexpected(QStringLiteral("Invalid or unsupported block '%1'.").arg(object["kind"].toString()));
    for (const auto* flag : {"exported", "disabled", "inverted"})
        if (object.contains(flag) && !object[flag].isBool())
            return std::unexpected(QStringLiteral("A block has an invalid %1 flag.").arg(QString::fromLatin1(flag)));
    for (const auto* label : {"description", "notes"})
        if (object.contains(label) && !object[label].isString())
            return std::unexpected(QStringLiteral("A block has invalid %1 text.").arg(QString::fromLatin1(label)));
    Block result{std::move(id), std::move(*content), {}, {}, object["exported"].toBool()};
    result.disabled = object["disabled"].toBool();
    result.inverted = object["inverted"].toBool();
    result.description = object["description"].toString().toStdString();
    result.notes = object["notes"].toString().toStdString();
    if (isEvent(result) && !object["actions"].isArray())
        return std::unexpected(QStringLiteral("An event is missing its actions."));
    const auto decodeList = [&](const char* key, std::vector<Block>& output) -> std::expected<void, QString> {
        if (!object.contains(key))
            return {};
        if (!object[key].isArray() || (version < conditionalSheetVersion && std::string_view(key) == "conditions"))
            return std::unexpected(QStringLiteral("This sheet version does not support the event block list."));
        for (const auto& item : object[key].toArray()) {
            auto block = decodeBlock(item, version);
            if (!block)
                return std::unexpected(block.error());
            output.push_back(std::move(*block));
        }
        return {};
    };
    if (const auto status = decodeList("actions", result.children); !status)
        return std::unexpected(status.error());
    if (const auto status = decodeList("conditions", result.conditions); !status)
        return std::unexpected(status.error());
    return result;
}

} // namespace

QByteArray encodeClipboard(const std::vector<ClipboardBlock>& blocks)
{
    QJsonArray payload;
    for (const auto& item : blocks)
        payload.push_back(QJsonObject{{"block", encodeBlock(item.block)}, {"condition", item.condition}});
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

std::expected<std::vector<ClipboardBlock>, QString> decodeClipboard(const QByteArray& data)
{
    const auto payload = QJsonDocument::fromJson(data);
    if (!payload.isArray() || payload.array().isEmpty())
        return std::unexpected(QStringLiteral("The clipboard has no FlowLang blocks."));
    std::vector<ClipboardBlock> blocks;
    for (const auto& item : payload.array()) {
        const auto object = item.toObject();
        auto block = decodeBlock(object["block"], typedSheetVersion);
        if (!block)
            return std::unexpected(block.error());
        blocks.push_back({std::move(*block), object["condition"].toBool()});
    }
    return blocks;
}

std::string newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

QJsonObject encode(const Document& document)
{
    QJsonArray blocks;
    for (const auto& block : document.blocks)
        blocks.append(encodeBlock(block));
    int version = schemaVersion;
    if (document.kind != SheetKind::Flow || std::ranges::any_of(document.blocks, requiresTypedSheet))
        version = typedSheetVersion;
    else if (std::ranges::any_of(document.blocks, hasAdditionalConditions))
        version = conditionalSheetVersion;
    const auto* format = document.kind == SheetKind::Module ? "flowlang.module" :
        document.kind == SheetKind::Types ? "flowlang.types" : "flowlang.sheet";
    QJsonObject result{{"format", format}, {"version", version}, {"id", text(document.id)}, {"blocks", blocks}};
    if (document.kind == SheetKind::Module) {
        result["name"] = text(document.module);
        result["imports"] = stringList(document.imports);
    }
    if (!document.importedModules.empty())
        result["resolvedImports"] = stringList(document.importedModules);
    return result;
}

std::expected<Document, QString> decodeDocument(const QJsonObject& object)
{
    const int version = object["version"].toInt();
    const bool types = hasHeader(object, "flowlang.types", version);
    const bool module = hasHeader(object, "flowlang.module", version);
    if (version < (types || module ? typedSheetVersion : schemaVersion) || version > typedSheetVersion ||
        (!types && !module && !hasHeader(object, "flowlang.sheet", version)) || !object["blocks"].isArray()) {
        return std::unexpected(QStringLiteral("Invalid or unsupported FlowLang source format."));
    }
    Document result{object["id"].toString().toStdString(), {},
        module ? SheetKind::Module : types ? SheetKind::Types : SheetKind::Flow};
    if (module) {
        result.module = object["name"].toString().toStdString();
        if (result.module.empty() || !readStrings(object["imports"], result.imports))
            return std::unexpected(QStringLiteral("Invalid module name or imports."));
    }
    if (!readStrings(object["resolvedImports"], result.importedModules))
        return std::unexpected(QStringLiteral("Invalid resolved module imports."));
    for (const auto& item : object["blocks"].toArray()) {
        auto block = decodeBlock(item, version);
        if (!block)
            return std::unexpected(block.error());
        result.blocks.push_back(std::move(*block));
    }
    if (auto status = validate(result); !status)
        return std::unexpected(QString::fromStdString(status.error()));
    return result;
}

std::expected<Document, QString> readDocument(const QString& path)
{
    auto document = readObject(path).and_then(decodeDocument);
    if (document && sheetKind(QFileInfo(path).fileName().toStdString()) != document->kind)
        return std::unexpected(QStringLiteral("The sheet format does not match its filename extension."));
    return document;
}

std::expected<Project, QString> readProject(const QString& path)
{
    auto parsed = readObject(path);
    if (!parsed)
        return std::unexpected(parsed.error());
    const auto& object = *parsed;
    if (!hasHeader(object, "flowlang.project") || !object["name"].isString() ||
        !object["sheets"].isArray()) {
        return std::unexpected(QStringLiteral("Invalid or unsupported FlowLang project format."));
    }
    Project project{object["id"].toString().toStdString(), object["name"].toString().toStdString(), {}};
    for (const auto& file : object["sheets"].toArray()) {
        if (!file.isString())
            return std::unexpected(QStringLiteral("Invalid project sheet path."));
        project.sheets.push_back(file.toString().toStdString());
    }
    if (!readStrings(object["imports"], project.imports))
        return std::unexpected(QStringLiteral("Invalid project imports."));
    if (!readStrings(object["assets"], project.assets))
        return std::unexpected(QStringLiteral("Invalid project assets."));
    if (auto status = validate(project); !status)
        return std::unexpected(QString::fromStdString(status.error()));
    return project;
}

std::expected<Sources, QString> loadSources(const QString& projectPath, const Project& project, const ReadSheet& read)
{
    Sources sources;
    QHash<QString, QString> loaded;
    QHash<QString, QString> names;
    QStringList chain;
    const auto import = [&](const auto& self, const QDir& base, const std::string& name)
        -> std::expected<QString, QString> {
        const QFileInfo file(base.filePath(text(name)));
        if (!QDir::isRelativePath(text(name)) || sheetKind(name) != SheetKind::Module)
            return std::unexpected(QStringLiteral("Choose a relative .module path. %1").arg(text(name)));
        const auto path = file.canonicalFilePath();
        if (path.isEmpty())
            return std::unexpected(QStringLiteral("Module not found. %1").arg(file.absoluteFilePath()));
        if (chain.contains(path))
            return std::unexpected(QStringLiteral("Circular module import. %1").arg((chain + QStringList{path}).join(" → ")));
        if (const auto found = loaded.constFind(path); found != loaded.cend())
            return *found;
        if (chain.size() >= 64)
            return std::unexpected(QStringLiteral("Module imports are nested too deeply. %1").arg(path));
        auto document = read(path);
        if (!document)
            return std::unexpected(QStringLiteral("%1: %2").arg(path, document.error()));
        const auto module = text(document->module);
        if (document->kind != SheetKind::Module || module.isEmpty())
            return std::unexpected(QStringLiteral("Expected a module at %1.").arg(path));
        if (names.contains(module))
            return std::unexpected(QStringLiteral("Modules %1 and %2 both declare %3.").arg(names.value(module), path, module));
        names.insert(module, path);
        chain.append(path);
        document->importedModules.clear();
        for (const auto& dependency : document->imports) {
            auto resolved = self(self, file.canonicalPath(), dependency);
            if (!resolved)
                return std::unexpected(QStringLiteral("%1: %2").arg(path, resolved.error()));
            if (!importsModule(*document, resolved->toStdString()))
                document->importedModules.push_back(resolved->toStdString());
        }
        chain.removeLast();
        loaded.insert(path, module);
        sources.paths.append(path);
        sources.documents.push_back(std::move(*document));
        return module;
    };
    const auto folder = QFileInfo(projectPath).absoluteDir();
    for (const auto& name : project.assets)
        sources.assets.append(folder.filePath(text(name)));
    std::vector<std::string> imports;
    for (const auto& name : project.imports) {
        auto resolved = import(import, folder, name);
        if (!resolved)
            return std::unexpected(resolved.error());
        if (std::ranges::find(imports, resolved->toStdString()) == imports.end())
            imports.push_back(resolved->toStdString());
    }
    for (const auto& name : project.sheets) {
        const auto path = folder.filePath(text(name));
        if (QFileInfo(path).isSymLink())
            return std::unexpected(QStringLiteral("Source sheet links are unsupported. %1").arg(path));
        auto document = read(path);
        if (!document)
            return std::unexpected(QStringLiteral("%1: %2").arg(path, document.error()));
        document->importedModules = imports;
        sources.paths.append(path);
        sources.documents.push_back(std::move(*document));
    }
    return sources;
}

std::expected<void, QString> writeBytes(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return std::unexpected(file.errorString());
    return {};
}

std::expected<void, QString> write(const QString& path, const Document& document)
{
    if (auto status = validate(document); !status)
        return std::unexpected(QString::fromStdString(status.error()));
    if (sheetKind(QFileInfo(path).fileName().toStdString()) != document.kind)
        return std::unexpected(QStringLiteral("The sheet format does not match its filename extension."));
    return writeBytes(path, QJsonDocument(encode(document)).toJson());
}

std::expected<void, QString> write(const QString& path, const Project& project)
{
    if (auto status = validate(project); !status)
        return std::unexpected(QString::fromStdString(status.error()));
    QJsonObject object{{"format", "flowlang.project"}, {"version", schemaVersion},
        {"id", QString::fromStdString(project.id)}, {"name", QString::fromStdString(project.name)},
        {"sheets", stringList(project.sheets)}};
    if (!project.imports.empty())
        object["imports"] = stringList(project.imports);
    if (!project.assets.empty())
        object["assets"] = stringList(project.assets);
    return writeBytes(path, QJsonDocument(object).toJson());
}

} // namespace flow::storage
