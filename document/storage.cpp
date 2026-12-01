#include "document/storage.h"
#include "document/data.h"
#include "document/uilayout.h"

#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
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
        if (!builtin || *builtin > Type::Boolean || global->constant)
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

bool readStrings(const QJsonValue& value, std::vector<std::string>& result, bool allowEmpty = false)
{
    if (value.isUndefined())
        return true;
    if (!value.isArray())
        return false;
    for (const auto& item : value.toArray()) {
        if (!item.isString() || (!allowEmpty && item.toString().isEmpty()) || item.toString().contains(QChar(u'\0')))
            return false;
        result.push_back(item.toString().toStdString());
    }
    return true;
}

QJsonArray encodeParameters(const std::vector<Parameter>& parameters)
{
    QJsonArray result;
    for (const auto& item : parameters) {
        QJsonObject encoded{{"name", text(item.name)}, {"type", text(typeName(item.type))}};
        if (item.initializer)
            encoded["default"] = text(*item.initializer);
        switch (item.assetKind) {
        case AssetKind::Any: break;
        case AssetKind::Image: encoded["assetKind"] = "image"; break;
        case AssetKind::Audio: encoded["assetKind"] = "audio"; break;
        case AssetKind::Font: encoded["assetKind"] = "font"; break;
        }
        result.append(encoded);
    }
    return result;
}

QJsonArray encodeTypeParameters(const std::vector<TypeParameter>& parameters)
{
    QJsonArray result;
    for (const auto& parameter : parameters) {
        QJsonObject item{{"name", text(parameter.name)}};
        if (!parameter.constraint.empty())
            item["constraint"] = text(parameter.constraint);
        result.append(item);
    }
    return result;
}

bool readTypeParameters(const QJsonValue& value, std::vector<TypeParameter>& output)
{
    if (value.isUndefined())
        return true;
    if (!value.isArray())
        return false;
    for (const auto entry : value.toArray()) {
        const auto item = entry.toObject();
        if (!item["name"].isString() || (item.contains("constraint") && !item["constraint"].isString()))
            return false;
        output.push_back({item["name"].toString().toStdString(), item["constraint"].toString().toStdString()});
    }
    return true;
}

void encodeVariable(QJsonObject& object, const Global& variable)
{
    object["name"] = text(variable.name);
    object["type"] = text(typeName(variable.type));
    object["initializer"] = text(variable.initializer);
    if (variable.constant)
        object["constant"] = true;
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
    if (!block.accent.empty())
        result["accent"] = text(block.accent);
    if (!block.badge.empty())
        result["badge"] = text(block.badge);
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
    } else if (const auto* item = std::get_if<If>(&block.content)) {
        result["kind"] = "if";
        result["test"] = text(item->test);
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
    } else if (std::holds_alternative<Defer>(block.content)) {
        result["kind"] = "defer";
    } else if (const auto* item = std::get_if<Scene>(&block.content)) {
        result["kind"] = "scene";
        result["name"] = text(item->name);
        if (!item->parameters.empty())
            result["parameters"] = encodeParameters(item->parameters);
        if (item->result != DeclaredType{Type::Void})
            result["returns"] = text(typeName(item->result));
    } else if (const auto* item = std::get_if<ScenePhase>(&block.content)) {
        result["kind"] = *item == ScenePhase::Enter ? "sceneEnter" :
            *item == ScenePhase::Update ? "sceneUpdate" : *item == ScenePhase::Draw ? "sceneDraw" :
            *item == ScenePhase::Suspend ? "sceneSuspend" : *item == ScenePhase::Resume ? "sceneResume" : "sceneExit";
    } else if (const auto* item = std::get_if<RunScenes>(&block.content)) {
        result["kind"] = "runScenes";
        result["initial"] = text(item->initial);
        if (!item->arguments.empty())
            result["arguments"] = stringList(item->arguments);
    } else if (const auto* item = std::get_if<GoToScene>(&block.content)) {
        result["kind"] = item->push ? "pushScene" : "goToScene";
        result["target"] = text(item->target);
        if (!item->arguments.empty())
            result["arguments"] = stringList(item->arguments);
        if (item->push && !item->destination.empty())
            result["destination"] = text(item->destination);
    } else if (const auto* item = std::get_if<PopScene>(&block.content)) {
        result["kind"] = "popScene";
        if (!item->value.empty())
            result["value"] = text(item->value);
    } else if (const auto* item = std::get_if<SceneTimer>(&block.content)) {
        result["kind"] = "startSceneTimer";
        result["name"] = text(item->name);
        result["seconds"] = text(item->seconds);
        result["repeat"] = item->repeat;
    } else if (const auto* item = std::get_if<TestCase>(&block.content)) {
        result["kind"] = "test";
        result["name"] = text(item->name);
    } else if (const auto* item = std::get_if<Assertion>(&block.content)) {
        result["kind"] = "assertion";
        result["assertion"] = text(assertionName(item->kind));
        result["actual"] = text(item->actual);
        if (item->kind == AssertionKind::Equal || item->kind == AssertionKind::Near)
            result["expected"] = text(item->expected);
        if (item->kind == AssertionKind::Near)
            result["tolerance"] = text(item->tolerance);
    } else if (const auto* item = std::get_if<CancelSceneTimer>(&block.content)) {
        result["kind"] = "cancelSceneTimer";
        result["name"] = text(item->name);
    } else if (std::holds_alternative<StopScenes>(block.content)) {
        result["kind"] = "stopScenes";
    } else if (const auto* item = std::get_if<Group>(&block.content)) {
        result["kind"] = "group";
        result["name"] = text(item->name);
    } else if (const auto* item = std::get_if<LoopControl>(&block.content)) {
        result["kind"] = *item == LoopControl::Break ? "break" : "continue";
    } else if (const auto* item = std::get_if<Record>(&block.content)) {
        result["kind"] = item->byValue ? "valueStruct" : "struct";
        result["name"] = text(item->name);
        result["fields"] = encodeParameters(item->fields);
        if (!item->typeParameters.empty())
            result["typeParameters"] = encodeTypeParameters(item->typeParameters);
        if (!item->interfaces.empty())
            result["interfaces"] = stringList(item->interfaces);
    } else if (const auto* item = std::get_if<Interface>(&block.content)) {
        result["kind"] = "interface";
        result["name"] = text(item->name);
        QJsonArray members;
        for (const auto& member : item->members)
            members.push_back(QJsonObject{{"name", text(member.name)}, {"parameters", encodeParameters(member.parameters)},
                {"result", text(typeName(member.result))}, {"property", member.property}});
        result["members"] = members;
    } else if (const auto* item = std::get_if<Routine>(&block.content)) {
        result["kind"] = "routine";
        result["name"] = text(item->name);
        result["owner"] = text(item->owner);
        result["result"] = text(typeName(item->result));
        result["parameters"] = encodeParameters(item->parameters);
        if (!item->typeParameters.empty())
            result["typeParameters"] = encodeTypeParameters(item->typeParameters);
        if (item->role != Routine::Role::Ordinary)
            result["role"] = item->role == Routine::Role::Constructor ? "constructor" : "property";
        if (!item->nativeSymbol.empty()) {
            result["nativeSymbol"] = text(item->nativeSymbol);
        }
        if (!item->nativeCategory.empty())
            result["nativeCategory"] = text(item->nativeCategory);
        if (!item->nativeAssetSymbol.empty())
            result["nativeAssetSymbol"] = text(item->nativeAssetSymbol);
        if (!item->firstArgumentChoices.empty())
            result["firstArgumentChoices"] = stringList(item->firstArgumentChoices);
    } else if (const auto* item = std::get_if<Invoke>(&block.content)) {
        result["kind"] = "invoke";
        result["target"] = text(item->target);
        QJsonArray arguments;
        for (const auto& argument : item->arguments)
            arguments.append(text(argument));
        result["arguments"] = arguments;
        if (!item->argumentNames.empty())
            result["argumentNames"] = stringList(item->argumentNames);
        if (!item->destination.empty())
            result["destination"] = text(item->destination);
        if (item->declareResult)
            result["declareResult"] = true;
    } else if (const auto* item = std::get_if<EventAction>(&block.content)) {
        result["kind"] = item->operation == EventOperation::Subscribe ? "subscribe" :
            item->operation == EventOperation::Unsubscribe ? "unsubscribe" : "emit";
        result["key"] = text(item->key);
        result["argument"] = text(item->argument);
    } else if (const auto* item = std::get_if<Return>(&block.content)) {
        result["kind"] = "return";
        result["value"] = text(item->value);
    } else if (const auto* item = std::get_if<Unwrap>(&block.content)) {
        result["kind"] = "unwrap";
        result["name"] = text(item->name);
        result["value"] = text(item->value);
    } else if (const auto* item = std::get_if<Match>(&block.content)) {
        result["kind"] = "match";
        result["subject"] = text(item->subject);
    } else if (const auto* item = std::get_if<MatchArm>(&block.content)) {
        result["kind"] = "matchArm";
        result["pattern"] = text(item->pattern);
        result["binding"] = text(item->binding);
    } else if (const auto* item = std::get_if<Enum>(&block.content)) {
        result["kind"] = "enum";
        result["name"] = text(item->name);
        QJsonArray members;
        for (const auto& member : item->members)
            members.append(text(member));
        result["members"] = members;
        if (!item->values.empty()) {
            QJsonArray values;
            for (const auto value : item->values)
                values.append(value ? QJsonValue(QString::number(*value)) : QJsonValue(QJsonValue::Null));
            result["values"] = values;
        }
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
        if (!type || !fields["name"].isString() || (fields.contains("default") && !fields["default"].isString()))
            return std::nullopt;
        result.push_back({fields["name"].toString().toStdString(), std::move(*type),
            fields.contains("default") ? std::optional(fields["default"].toString().toStdString()) : std::nullopt});
        if (const auto asset = fields["assetKind"]; !asset.isUndefined()) {
            if (result.back().type != DeclaredType{Type::String})
                return std::nullopt;
            if (asset == "image") result.back().assetKind = AssetKind::Image;
            else if (asset == "audio") result.back().assetKind = AssetKind::Audio;
            else if (asset == "font") result.back().assetKind = AssetKind::Font;
            else return std::nullopt;
        }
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
            if (object.contains("constant") && !object["constant"].isBool())
                return std::nullopt;
            Global variable{string("name"), std::move(*type), string("initializer"), object["constant"].toBool()};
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
    if (kind == "defer")
        return Defer{};
    if (kind == "scene" && object["name"].isString()) {
        Scene scene{string("name")};
        if (!object["parameters"].isUndefined()) {
            auto parameters = decodeParameters(object["parameters"]);
            if (!parameters)
                return std::nullopt;
            scene.parameters = std::move(*parameters);
        }
        if (!object["returns"].isUndefined()) {
            if (!object["returns"].isString() || object["returns"].toString().isEmpty())
                return std::nullopt;
            const auto result = string("returns");
            if (const auto type = builtinType(result))
                scene.result = *type;
            else if (result != "void")
                scene.result = result;
        }
        return scene;
    }
    if (kind == "sceneEnter")
        return ScenePhase::Enter;
    if (kind == "sceneUpdate")
        return ScenePhase::Update;
    if (kind == "sceneDraw")
        return ScenePhase::Draw;
    if (kind == "sceneSuspend")
        return ScenePhase::Suspend;
    if (kind == "sceneResume")
        return ScenePhase::Resume;
    if (kind == "sceneExit")
        return ScenePhase::Exit;
    if (kind == "runScenes" || kind == "goToScene" || kind == "pushScene") {
        const auto key = kind == "runScenes" ? "initial" : "target";
        std::vector<std::string> arguments;
        if (!object[key].isString() || !readStrings(object["arguments"], arguments, true))
            return std::nullopt;
        if (kind == "runScenes")
            return RunScenes{string(key), std::move(arguments)};
        if (!object["destination"].isUndefined() && (kind != "pushScene" || !object["destination"].isString()))
            return std::nullopt;
        return GoToScene{string(key), std::move(arguments), kind == "pushScene", string("destination")};
    }
    if (kind == "popScene" && (object["value"].isUndefined() || object["value"].isString()))
        return PopScene{string("value")};
    if (kind == "startSceneTimer" && object["name"].isString() && object["seconds"].isString() && object["repeat"].isBool())
        return SceneTimer{string("name"), string("seconds"), object["repeat"].toBool()};
    if (kind == "test" && object["name"].isString())
        return TestCase{string("name")};
    if (kind == "assertion" && object["actual"].isString()) {
        for (const auto kind : {AssertionKind::True, AssertionKind::False, AssertionKind::Equal, AssertionKind::Near,
                AssertionKind::HasValue, AssertionKind::IsNone, AssertionKind::IsOk, AssertionKind::IsErr})
            if (string("assertion") == assertionName(kind))
                return Assertion{kind, string("actual"), string("expected"), string("tolerance")};
    }
    if (kind == "cancelSceneTimer" && object["name"].isString())
        return CancelSceneTimer{string("name")};
    if (kind == "stopScenes")
        return StopScenes{};
    if (kind == "group" && object["name"].isString())
        return Group{string("name")};
    if (kind == "break")
        return LoopControl::Break;
    if (kind == "continue")
        return LoopControl::Continue;
    if ((kind == "struct" || kind == "valueStruct") && object["name"].isString()) {
        if (auto fields = decodeParameters(object["fields"])) {
            Record record{string("name"), kind == "valueStruct", std::move(*fields)};
            if (readTypeParameters(object["typeParameters"], record.typeParameters) &&
                readStrings(object["interfaces"], record.interfaces))
                return record;
        }
    }
    if (kind == "interface" && object["name"].isString() && object["members"].isArray()) {
        Interface contract{string("name"), {}};
        for (const auto entry : object["members"].toArray()) {
            const auto item = entry.toObject();
            auto parameters = decodeParameters(item["parameters"]);
            auto result = decodeType(item["result"], version);
            if (!item["name"].isString() || !parameters || !result ||
                (item.contains("property") && !item["property"].isBool()))
                return std::nullopt;
            contract.members.push_back({item["name"].toString().toStdString(), std::move(*parameters),
                std::move(*result), item["property"].toBool()});
        }
        return contract;
    }
    if (kind == "routine" && object["name"].isString() && object["owner"].isString()) {
        auto parameters = decodeParameters(object["parameters"]);
        auto result = decodeType(object["result"], version);
        auto role = Routine::Role::Ordinary;
        if (object.contains("role")) {
            if (object["role"] == "constructor")
                role = Routine::Role::Constructor;
            else if (object["role"] == "property")
                role = Routine::Role::Property;
            else
                return std::nullopt;
        }
        if (parameters && result) {
            Routine routine{string("name"), string("owner"), std::move(*result), std::move(*parameters), role};
            if ((object.contains("nativeSymbol") && !object["nativeSymbol"].isString()) ||
                (object.contains("nativeCategory") && !object["nativeCategory"].isString()) ||
                (object.contains("nativeAssetSymbol") && !object["nativeAssetSymbol"].isString()))
                return std::nullopt;
            routine.nativeSymbol = string("nativeSymbol");
            routine.nativeAssetSymbol = string("nativeAssetSymbol");
            routine.nativeCategory = string("nativeCategory");
            if (readTypeParameters(object["typeParameters"], routine.typeParameters) &&
                readStrings(object["firstArgumentChoices"], routine.firstArgumentChoices))
                return routine;
        }
    }
    if (kind == "invoke" && object["target"].isString() && object["arguments"].isArray()) {
        Invoke call{string("target"), {}};
        call.destination = object["destination"].toString().toStdString();
        if (object.contains("declareResult") && !object["declareResult"].isBool())
            return std::nullopt;
        call.declareResult = object["declareResult"].toBool();
        for (const auto& arg : object["arguments"].toArray()) {
            if (!arg.isString())
                return std::nullopt;
            call.arguments.push_back(arg.toString().toStdString());
        }
        if (!readStrings(object["argumentNames"], call.argumentNames, true) ||
            (!call.argumentNames.empty() && call.argumentNames.size() != call.arguments.size()))
            return std::nullopt;
        return call;
    }
    if ((kind == "subscribe" || kind == "unsubscribe" || kind == "emit") &&
        object["key"].isString() && object["argument"].isString()) {
        return EventAction{kind == "subscribe" ? EventOperation::Subscribe : kind == "unsubscribe" ?
            EventOperation::Unsubscribe : EventOperation::Emit, string("key"), string("argument")};
    }
    if (kind == "return" && object["value"].isString())
        return Return{string("value")};
    if (kind == "unwrap" && object["name"].isString() && object["value"].isString())
        return Unwrap{string("name"), string("value")};
    if (kind == "match" && object["subject"].isString())
        return Match{string("subject")};
    if (kind == "matchArm" && object["pattern"].isString() && (!object.contains("binding") || object["binding"].isString()))
        return MatchArm{string("pattern"), string("binding")};
    if (kind == "enum" && object["name"].isString() && object["members"].isArray()) {
        Enum declaration{string("name"), {}};
        for (const auto& member : object["members"].toArray()) {
            if (!member.isString())
                return std::nullopt;
            declaration.members.push_back(member.toString().toStdString());
        }
        if (object.contains("values")) {
            const auto values = object["values"].toArray();
            if (!object["values"].isArray() || static_cast<std::size_t>(values.size()) != declaration.members.size())
                return std::nullopt;
            for (const auto value : values) {
                if (value.isNull()) {
                    declaration.values.emplace_back();
                } else {
                    bool ok = false;
                    const auto number = value.toString().toLongLong(&ok);
                    if (!ok)
                        return std::nullopt;
                    declaration.values.emplace_back(number);
                }
            }
        }
        return declaration;
    }
    if (kind == "if" && object["test"].isString())
        return If{string("test")};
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
    for (const auto* label : {"description", "notes", "accent", "badge"})
        if (object.contains(label) && !object[label].isString())
            return std::unexpected(QStringLiteral("A block has invalid %1 text.").arg(QString::fromLatin1(label)));
    Block result{std::move(id), std::move(*content), {}, {}, object["exported"].toBool()};
    result.disabled = object["disabled"].toBool();
    result.inverted = object["inverted"].toBool();
    result.description = object["description"].toString().toStdString();
    result.notes = object["notes"].toString().toStdString();
    result.accent = object["accent"].toString().toStdString();
    result.badge = object["badge"].toString().toStdString();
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
        document.kind == SheetKind::Types ? "flowlang.types" :
        document.kind == SheetKind::Scene ? "flowlang.scene" :
        document.kind == SheetKind::Functions ? "flowlang.func" :
        document.kind == SheetKind::Tests ? "flowlang.test" : "flowlang.sheet";
    QJsonObject result{{"format", format}, {"version", version}, {"id", text(document.id)}, {"blocks", blocks}};
    if (document.kind == SheetKind::Module) {
        result["name"] = text(document.module);
        result["imports"] = stringList(document.imports);
    }
    if (!document.importedModules.empty())
        result["resolvedImports"] = stringList(document.importedModules);
    if (document.generatedData)
        result["generatedData"] = true;
    if (document.native) {
        QJsonArray targets;
        for (const auto& artifact : document.native->artifacts)
            targets.append(QJsonObject{{"target", text(artifact.target)}, {"library", text(artifact.library)},
                {"archives", stringList(artifact.archives)}, {"linkArguments", stringList(artifact.linkArguments)}});
        result["native"] = QJsonObject{{"libraryVersion", text(document.native->libraryVersion)},
            {"bindingVersion", text(document.native->bindingVersion)}, {"targets", targets}};
    }
    return result;
}

std::expected<Document, QString> decodeDocument(const QJsonObject& object)
{
    const int version = object["version"].toInt();
    const bool types = hasHeader(object, "flowlang.types", version);
    const bool module = hasHeader(object, "flowlang.module", version);
    const bool scene = hasHeader(object, "flowlang.scene", version);
    const bool functions = hasHeader(object, "flowlang.func", version);
    const bool tests = hasHeader(object, "flowlang.test", version);
    const bool specialized = types || module || scene || functions || tests;
    if (version < (specialized ? typedSheetVersion : schemaVersion) || version > typedSheetVersion ||
        (!specialized && !hasHeader(object, "flowlang.sheet", version)) || !object["blocks"].isArray()) {
        return std::unexpected(QStringLiteral("Invalid or unsupported FlowLang source format."));
    }
    Document result{object["id"].toString().toStdString(), {},
        module ? SheetKind::Module : types ? SheetKind::Types : scene ? SheetKind::Scene :
        functions ? SheetKind::Functions : tests ? SheetKind::Tests : SheetKind::Flow};
    if (module) {
        result.module = object["name"].toString().toStdString();
        if (result.module.empty() || !readStrings(object["imports"], result.imports))
            return std::unexpected(QStringLiteral("Invalid module name or imports."));
    }
    if (!readStrings(object["resolvedImports"], result.importedModules))
        return std::unexpected(QStringLiteral("Invalid resolved module imports."));
    result.generatedData = module && object["generatedData"].toBool();
    if (object.contains("native")) {
        const auto spec = object["native"].toObject();
        if (!module || !spec["libraryVersion"].isString() || !spec["bindingVersion"].isString() ||
            !spec["targets"].isArray())
            return std::unexpected(QStringLiteral("Invalid native module configuration."));
        result.native.emplace(spec["libraryVersion"].toString().toStdString(), spec["bindingVersion"].toString().toStdString());
        for (const auto& item : spec["targets"].toArray()) {
            const auto target = item.toObject();
            if (!target["target"].isString() || (target.contains("library") && !target["library"].isString()))
                return std::unexpected(QStringLiteral("Invalid native module target."));
            NativeArtifact artifact{target["target"].toString().toStdString(), target["library"].toString().toStdString()};
            if (!readStrings(target["archives"], artifact.archives) ||
                !readStrings(target["linkArguments"], artifact.linkArguments))
                return std::unexpected(QStringLiteral("Invalid native module archives or linker arguments."));
            result.native->artifacts.push_back(std::move(artifact));
        }
    }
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

namespace {

std::expected<ArgumentHints, QString> argumentHints(const QString& value)
{
    if (value == "multiple")
        return ArgumentHints::Multiple;
    if (value == "all")
        return ArgumentHints::All;
    if (value == "off")
        return ArgumentHints::Off;
    return std::unexpected(QStringLiteral("ArgumentHints must be multiple, all, or off."));
}

constexpr std::array gameDimensions{"Width", "Height", "ViewportWidth", "ViewportHeight"};
constexpr std::array gameFlags{"Resizable", "HighDpi", "VSync"};

std::expected<Project, QString> readProjectSettings(const QString& path)
{
    const QSettings settings(path, QSettings::IniFormat);
    bool versionOk = false;
    const int version = settings.value("Project/Version").toInt(&versionOk);
    if (settings.status() != QSettings::NoError || !versionOk || version != schemaVersion)
        return std::unexpected(QStringLiteral("Invalid or unsupported FlowLang project settings format."));
    const auto string = [&](const QString& key) { return settings.value(key).toString().toStdString(); };
    const auto list = [&](const QString& key) {
        std::vector<std::string> result;
        for (const auto& item : settings.value(key).toStringList())
            result.push_back(item.toStdString());
        return result;
    };
    const auto boolean = [&](const QString& key, bool fallback) -> std::expected<bool, QString> {
        if (!settings.contains(key))
            return fallback;
        const auto value = settings.value(key).toString();
        if (value == "true" || value == "false")
            return value == "true";
        return std::unexpected(QStringLiteral("%1 must be true or false.").arg(key));
    };
    Project project{string("Project/Id"), string("Project/Name"), list("Sources/Sheets"),
        list("Sources/Imports"), list("Resources/Assets")};
    if (settings.childGroups().contains("GameWindow")) {
        GameWindowSettings window;
        auto values = window.values();
        const auto key = [](const char* name) { return QStringLiteral("GameWindow/") + name; };
        for (std::size_t i = 0; i < gameDimensions.size(); ++i) {
            bool ok = false;
            values[i] = settings.value(key(gameDimensions[i]), values[i]).toInt(&ok);
            if (!ok)
                return std::unexpected(QStringLiteral("%1 must be a number.").arg(key(gameDimensions[i])));
        }
        const auto mode = windowOption<WindowMode>(windowModes, settings.value(key("Mode"), "windowed").toString().toStdString());
        const auto scale = windowOption<ViewportScale>(viewportScales, settings.value(key("Scale"), "fit").toString().toStdString());
        const auto image = [&](const char* name) {
            return windowOption<ImageFilter>(imageFilters, settings.value(key(name), "crisp").toString().toStdString());
        };
        const auto viewportFilter = image("ViewportFilter");
        const auto textureFilter = image("TextureFilter");
        if (!mode || !scale || !viewportFilter || !textureFilter)
            return std::unexpected(QStringLiteral("Invalid game window mode, viewport scale, or filter."));
        values[4] = int(*mode);
        values[5] = int(*scale);
        values[6] = int(*viewportFilter);
        values[7] = int(*textureFilter);
        for (std::size_t i = 0; i < gameFlags.size(); ++i) {
            const auto flag = boolean(key(gameFlags[i]), true);
            if (!flag)
                return std::unexpected(flag.error());
            values[8 + i] = *flag;
        }
        bool barsOk = false;
        const auto bars = settings.value(key("LetterboxColor"), "111b2fff").toString().toUInt(&barsOk, 16);
        values[11] = std::bit_cast<std::int32_t>(bars);
        const auto backend = windowOption<LinuxWindowBackend>(linuxWindowBackends,
            settings.value(key("LinuxBackend"), "auto").toString().toStdString());
        bool displayOk = false;
        values[13] = settings.value(key("Display"), 0).toInt(&displayOk);
        if (!backend || !displayOk)
            return std::unexpected(QStringLiteral("Invalid game window display or Linux backend."));
        const auto renderer = windowOption<GameRenderer>(gameRenderers,
            settings.value(key("Renderer"), "opengl").toString().toStdString());
        if (!renderer)
            return std::unexpected(QStringLiteral("Invalid game renderer."));
        values[12] = int(*backend);
        values[14] = int(*renderer);
        project.gameWindow = GameWindowSettings::decode(string(key("Title")), values);
        if (!barsOk || !project.gameWindow)
            return std::unexpected(QStringLiteral("Invalid game window or viewport settings."));
    }
    project.dataFiles = list("Resources/Data");
    project.uiFiles = list("Resources/UI");
    const auto bundle = boolean("Publishing/BundleAssets", false);
    if (!bundle)
        return std::unexpected(bundle.error());
    project.bundleAssets = *bundle;
    const auto hints = argumentHints(settings.value("Editor/ArgumentHints", "multiple").toString());
    if (!hints)
        return std::unexpected(hints.error());
    project.argumentHints = *hints;
    const auto libraries = list("Dependencies/NativeLibraries");
    for (std::size_t index = 0; index < libraries.size(); ++index) {
        const QString group = QStringLiteral("Native Library %1/").arg(index + 1);
        project.nativeVersions.push_back({libraries[index], string(group + "LibraryVersion"), string(group + "BindingVersion")});
    }
    const auto profiles = list("Publishing/BuildProfiles");
    for (std::size_t index = 0; index < profiles.size(); ++index) {
        const QString group = QStringLiteral("Build Profile %1/").arg(index + 1);
        const auto runOnHost = boolean(group + "RunOnHost", true);
        if (!runOnHost)
            return std::unexpected(runOnHost.error());
        const auto encrypted = boolean(group + "EncryptAssetPack", false);
        if (!encrypted)
            return std::unexpected(encrypted.error());
        bool chunkValid = false;
        const int chunkKiB = settings.value(group + "AssetChunkKiB", 256).toInt(&chunkValid);
        if (!chunkValid)
            return std::unexpected(QStringLiteral("AssetChunkKiB must be a number."));
        const auto bundle = boolean(group + "MacBundle", false);
        const auto universal = boolean(group + "MacUniversal", false);
        if (!bundle || !universal)
            return std::unexpected(bundle ? universal.error() : bundle.error());
        project.buildProfiles.push_back({profiles[index], list(group + "Targets"), *runOnHost, chunkKiB, *encrypted,
            {*bundle, *universal, string(group + "MacIdentifier"), string(group + "MacDisplayName"),
             settings.value(group + "MacVersion", "1.0.0").toString().toStdString(),
             settings.value(group + "MacMinimumVersion", "14.4").toString().toStdString(), string(group + "MacIcon")}});
    }
    for (const auto& key : list("Explorer/Folders")) {
        const auto separator = key.find('/');
        if (separator == std::string::npos)
            return std::unexpected(QStringLiteral("Invalid Project Explorer folder."));
        const auto encoded = QByteArray::fromStdString(key).toHex();
        project.explorerFolders.push_back({key.substr(0, separator), key.substr(separator + 1),
            list(QStringLiteral("ExplorerFiles/") + QString::fromLatin1(encoded))});
    }
    if (auto status = validate(project); !status)
        return std::unexpected(QString::fromStdString(status.error()));
    return project;
}

} // namespace

QJsonObject encodeGameWindow(const GameWindowSettings& window)
{
    QJsonArray values;
    for (const auto value : window.values())
        values.append(value);
    return {{"title", text(window.title)}, {"values", values}};
}

std::optional<GameWindowSettings> decodeGameWindow(const QJsonObject& object)
{
    const auto fields = object["values"].toArray();
    GameWindowSettings::Values values{};
    if (!object["title"].isString() || fields.size() != int(values.size()))
        return std::nullopt;
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto number = fields[int(i)].toInteger(INT64_MAX);
        if (!std::in_range<std::int32_t>(number))
            return std::nullopt;
        values[i] = std::int32_t(number);
    }
    return GameWindowSettings::decode(object["title"].toString().toStdString(), values);
}

std::expected<Project, QString> readProject(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::unexpected(file.errorString());
    auto prefix = file.peek(4096).trimmed();
    if (prefix.startsWith("\xef\xbb\xbf"))
        prefix = prefix.mid(3).trimmed();
    file.close();
    if (!prefix.startsWith('{'))
        return readProjectSettings(path);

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
    if (!readStrings(object["dataFiles"], project.dataFiles))
        return std::unexpected(QStringLiteral("Invalid project data files."));
    if (!readStrings(object["uiFiles"], project.uiFiles))
        return std::unexpected(QStringLiteral("Invalid project UI layout files."));
    if (object.contains("bundleAssets") && !object["bundleAssets"].isBool())
        return std::unexpected(QStringLiteral("The bundleAssets setting must be true or false."));
    project.bundleAssets = object["bundleAssets"].toBool();
    if (const auto value = object["argumentHints"]; !value.isUndefined()) {
        const auto hints = argumentHints(value.toString());
        if (!hints)
            return std::unexpected(hints.error());
        project.argumentHints = *hints;
    }
    if (object.contains("nativeVersions")) {
        const auto pins = object["nativeVersions"];
        if (!pins.isArray())
            return std::unexpected(QStringLiteral("Invalid native version pins."));
        for (const auto& item : pins.toArray()) {
            const auto pin = item.toObject();
            if (!pin["module"].isString() || !pin["libraryVersion"].isString() || !pin["bindingVersion"].isString())
                return std::unexpected(QStringLiteral("Invalid native version pin."));
            project.nativeVersions.push_back({pin["module"].toString().toStdString(),
                pin["libraryVersion"].toString().toStdString(), pin["bindingVersion"].toString().toStdString()});
        }
    }
    if (const auto profiles = object["buildProfiles"]; !profiles.isUndefined()) {
        if (!profiles.isArray())
            return std::unexpected(QStringLiteral("Invalid build profiles."));
        for (const auto& item : profiles.toArray()) {
            const auto profile = item.toObject();
            Project::BuildProfile value{profile["name"].toString().toStdString()};
            if (!profile["name"].isString() || !profile["targets"].isArray() ||
                !readStrings(profile["targets"], value.targets) ||
                (profile.contains("runOnHost") && !profile["runOnHost"].isBool()))
                return std::unexpected(QStringLiteral("Invalid build profile."));
            value.runOnHost = profile["runOnHost"].toBool(true);
            if ((profile.contains("assetChunkKiB") && !profile["assetChunkKiB"].isDouble()) ||
                (profile.contains("encryptAssetPack") && !profile["encryptAssetPack"].isBool()) ||
                (profile.contains("macBundle") && !profile["macBundle"].isObject()))
                return std::unexpected(QStringLiteral("Invalid build profile publish options."));
            value.packChunkKiB = profile["assetChunkKiB"].toInt(profile.contains("assetChunkKiB") ? 0 : 256);
            value.encryptPack = profile["encryptAssetPack"].toBool();
            if (const auto mac = profile["macBundle"].toObject(); !mac.isEmpty())
                value.macBundle = {mac["enabled"].toBool(), mac["universal"].toBool(),
                    mac["identifier"].toString().toStdString(), mac["displayName"].toString().toStdString(),
                    mac["version"].toString("1.0.0").toStdString(), mac["minimumVersion"].toString("14.4").toStdString(),
                    mac["icon"].toString().toStdString()};
            project.buildProfiles.push_back(std::move(value));
        }
    }
    if (auto status = validate(project); !status)
        return std::unexpected(QString::fromStdString(status.error()));
    return project;
}

std::expected<Sources, QString> loadSources(const QString& projectPath, const Project& project, const ReadSheet& read, bool includeTests)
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
        const auto pin = std::ranges::find(project.nativeVersions, document->module, &Project::NativeVersion::module);
        if (pin != project.nativeVersions.end() && (!document->native ||
            pin->libraryVersion != document->native->libraryVersion || pin->bindingVersion != document->native->bindingVersion))
            return std::unexpected(QStringLiteral("%1 requires %2 version %3 with binding %4. Imported file: %5")
                .arg(text(project.name), module, text(pin->libraryVersion), text(pin->bindingVersion), path));
        names.insert(module, path);
        if (document->native) {
            const QDir moduleDirectory(file.canonicalPath());
            const auto resolve = [&](std::string& artifact) {
                if (!artifact.empty())
                    artifact = QDir::cleanPath(moduleDirectory.absoluteFilePath(text(artifact))).toStdString();
            };
            for (auto& artifact : document->native->artifacts) {
                resolve(artifact.library);
                for (auto& archive : artifact.archives)
                    resolve(archive);
            }
        }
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
    std::vector<std::pair<QString, data::File>> roomFiles;
    QSet<QString> uiStyles;
    for (const auto& name : project.dataFiles) {
        const auto path = folder.filePath(text(name));
        auto file = data::read(path);
        if (!file)
            return std::unexpected(QStringLiteral("%1. %2").arg(path, file.error()));
        if (names.contains(file->name))
            return std::unexpected(QStringLiteral("The module name %1 is already used by %2.").arg(file->name, names.value(file->name)));
        auto document = data::compile(*file, folder.absolutePath());
        if (!document)
            return std::unexpected(QStringLiteral("%1. %2").arg(path, document.error()));
        names.insert(file->name, path);
        imports.push_back(file->name.toStdString());
        sources.paths.append(path);
        sources.documents.push_back(std::move(*document));
        if (!project.uiFiles.empty())
            uiStyles.unite(ui::skinStyles(*file));
        if (std::ranges::any_of(file->tables, [](const data::Table& table) {
                return table.kind == data::Kind::RoomObjects || !table.projection.room.isEmpty();
            }))
            roomFiles.emplace_back(path, std::move(*file));
    }
    for (const auto& name : project.uiFiles) {
        const auto path = folder.filePath(text(name));
        const auto issue = [&](const QString& detail) { return std::unexpected(QStringLiteral("%1. %2").arg(path, detail)); };
        if (!names.contains(QStringLiteral("GameUI")))
            return issue(QStringLiteral("Import the GameUI module to compile UI layouts."));
        if (QFileInfo(path).isSymLink())
            return issue(QStringLiteral("UI layout links are unsupported."));
        const auto file = ui::read(path);
        if (!file)
            return issue(file.error());
        if (names.contains(file->module))
            return issue(QStringLiteral("The module name %1 is already used by %2.").arg(file->module, names.value(file->module)));
        auto document = ui::compile(*file, uiStyles);
        if (!document)
            return issue(document.error());
        names.insert(file->module, path);
        imports.push_back(file->module.toStdString());
        sources.paths.append(path);
        sources.documents.push_back(std::move(*document));
    }
    for (const auto& name : project.sheets) {
        if (!includeTests && sheetKind(name) == SheetKind::Tests) {
            sources.testPaths.append(folder.filePath(text(name)));
            continue;
        }
        const auto path = folder.filePath(text(name));
        const QFileInfo sheet(path);
        const auto parent = sheet.absoluteDir().canonicalPath();
        const auto location = QDir(folder.canonicalPath()).relativeFilePath(parent);
        if (sheet.isSymLink() || (!parent.isEmpty() &&
            (location == ".." || location.startsWith("../") || !QDir::isRelativePath(location))))
            return std::unexpected(QStringLiteral("Source sheets must stay inside the project folder. %1").arg(path));
        auto document = read(path);
        if (!document)
            return std::unexpected(QStringLiteral("%1: %2").arg(path, document.error()));
        document->importedModules = imports;
        sources.paths.append(path);
        sources.documents.push_back(std::move(*document));
    }
    if (!roomFiles.empty()) {
        QStringList scenes;
        for (const auto& document : sources.documents)
            for (const auto& block : document.blocks)
                if (const auto* scene = std::get_if<Scene>(&block.content))
                    scenes.push_back(text(scene->name));
        for (const auto& [path, file] : roomFiles)
            if (const auto result = data::validateRooms(file, scenes); !result)
                return std::unexpected(QStringLiteral("%1. %2").arg(path, result.error()));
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
    // Keep INI serialization and the final atomic replacement on the project's filesystem.
    const auto directory = QFileInfo(path).absoluteDir();
    const auto failure = [&](const QString& detail) {
        return std::unexpected(QStringLiteral("Could not save project settings to %1. %2").arg(path, detail));
    };
    QTemporaryDir temporary(directory.filePath(QStringLiteral(".flowlang-project-XXXXXX")));
    if (!temporary.isValid())
        return failure(temporary.errorString());
    const auto settingsPath = temporary.filePath("project.ini");
    QSettings settings(settingsPath, QSettings::IniFormat);
    settings.setValue("Project/Version", schemaVersion);
    settings.setValue("Project/Id", text(project.id));
    settings.setValue("Project/Name", text(project.name));
    const auto setList = [&](const QString& key, const std::vector<std::string>& items) {
        if (items.empty())
            return;
        QStringList strings;
        for (const auto& item : items)
            strings.push_back(text(item));
        settings.setValue(key, strings);
    };
    setList("Sources/Sheets", project.sheets);
    setList("Sources/Imports", project.imports);
    setList("Resources/Assets", project.assets);
    setList("Resources/Data", project.dataFiles);
    setList("Resources/UI", project.uiFiles);
    settings.setValue("Publishing/BundleAssets", project.bundleAssets);
    if (project.gameWindow) {
        const auto& window = *project.gameWindow;
        settings.beginGroup("GameWindow");
        settings.setValue("Title", text(window.title));
        const auto values = window.values();
        for (std::size_t i = 0; i < gameDimensions.size(); ++i)
            settings.setValue(gameDimensions[i], values[i]);
        settings.setValue("Mode", text(windowModes[int(window.mode)]));
        settings.setValue("Scale", text(viewportScales[int(window.scale)]));
        settings.setValue("ViewportFilter", text(imageFilters[int(window.viewportFilter)]));
        settings.setValue("TextureFilter", text(imageFilters[int(window.textureFilter)]));
        settings.setValue("LinuxBackend", text(linuxWindowBackends[int(window.linuxBackend)]));
        settings.setValue("Display", window.display);
        settings.setValue("Renderer", text(gameRenderers[int(window.renderer)]));
        for (std::size_t i = 0; i < gameFlags.size(); ++i)
            settings.setValue(gameFlags[i], bool(values[8 + i]));
        settings.setValue("LetterboxColor", QStringLiteral("%1").arg(window.bars, 8, 16, QChar('0')));
        settings.endGroup();
    }
    switch (project.argumentHints) {
    case ArgumentHints::Multiple: break; // Omitted settings use the existing display behavior.
    case ArgumentHints::All: settings.setValue("Editor/ArgumentHints", "all"); break;
    case ArgumentHints::Off: settings.setValue("Editor/ArgumentHints", "off"); break;
    }
    std::vector<std::string> names;
    for (const auto& pin : project.nativeVersions) {
        names.push_back(pin.module);
        const QString group = QStringLiteral("Native Library %1/").arg(names.size());
        settings.setValue(group + "LibraryVersion", text(pin.libraryVersion));
        settings.setValue(group + "BindingVersion", text(pin.bindingVersion));
    }
    setList("Dependencies/NativeLibraries", names);
    names.clear();
    for (std::size_t index = 0; index < project.buildProfiles.size(); ++index) {
        const auto& profile = project.buildProfiles[index];
        names.push_back(profile.name);
        const QString group = QStringLiteral("Build Profile %1/").arg(index + 1);
        setList(group + "Targets", profile.targets);
        settings.setValue(group + "RunOnHost", profile.runOnHost);
        settings.setValue(group + "AssetChunkKiB", profile.packChunkKiB);
        settings.setValue(group + "EncryptAssetPack", profile.encryptPack);
        const auto& mac = profile.macBundle;
        if (mac.enabled || mac != Project::BuildProfile::MacBundle{}) {
            settings.setValue(group + "MacBundle", mac.enabled);
            settings.setValue(group + "MacUniversal", mac.universal);
            settings.setValue(group + "MacIdentifier", text(mac.identifier));
            settings.setValue(group + "MacDisplayName", text(mac.displayName));
            settings.setValue(group + "MacVersion", text(mac.version));
            settings.setValue(group + "MacMinimumVersion", text(mac.minimumVersion));
            settings.setValue(group + "MacIcon", text(mac.icon));
        }
    }
    setList("Publishing/BuildProfiles", names);
    names.clear();
    for (const auto& folder : project.explorerFolders) {
        const auto key = folder.category + "/" + folder.path;
        names.push_back(key);
        setList(QStringLiteral("ExplorerFiles/") + QString::fromLatin1(QByteArray::fromStdString(key).toHex()), folder.files);
    }
    setList("Explorer/Folders", names);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return failure(QStringLiteral("Could not prepare the settings file in the project folder."));
    QFile encoded(settingsPath);
    if (!encoded.open(QIODevice::ReadOnly))
        return failure(encoded.errorString());
    const auto bytes = encoded.readAll();
    if (encoded.error() != QFileDevice::NoError)
        return failure(encoded.errorString());
    if (const auto saved = writeBytes(path, bytes); !saved)
        return failure(saved.error());
    return {};
}

} // namespace flow::storage
