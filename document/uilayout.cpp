#include "document/uilayout.h"

#include "document/storage.h"
#include "document/data.h"

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace flow::ui {
namespace {

bool identifier(const QString& text)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    return pattern.match(text).hasMatch() && text != "true" && text != "false" && text != "self" &&
        !builtinType(text.toStdString());
}

QRegularExpressionMatchIterator fields(const QString& text)
{
    static const QRegularExpression pattern(QStringLiteral(R"(\{([A-Za-z_][A-Za-z0-9_]*)\})"));
    return pattern.globalMatch(text);
}

std::optional<QString> supported(const QString& type)
{
    for (const auto* allowed : {"string", "bool", "i64", "f64"})
        if (type == allowed)
            return type;
    return std::nullopt;
}

bool accepts(const QString& type, const QJsonValue& value)
{
    if (type == "string") return value.isString();
    if (type == "bool") return value.isBool();
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    return std::isfinite(number) && (type == "f64" || (number == std::trunc(number) &&
        number >= -9007199254740991.0 && number <= 9007199254740991.0));
}

std::string quote(QString text)
{
    text.replace(u'\\', QStringLiteral("\\\\")).replace(u'"', QStringLiteral("\\\""))
        .replace(u'\n', QStringLiteral("\\n")).replace(u'\r', QStringLiteral("\\r"))
        .replace(u'\t', QStringLiteral("\\t")).replace(QChar(0), QStringLiteral("\\0"));
    return ('"' + text + '"').toStdString();
}

std::string number(double number)
{
    auto result = QString::number(number, 'g', 17);
    if (!result.contains(u'.') && !result.contains(u'e'))
        result += ".0";
    return result.toStdString();
}

std::string literal(const QJsonValue& value, const QString& type)
{
    if (value.isString()) return quote(value.toString());
    if (value.isBool()) return value.toBool() ? "true" : "false";
    return type == "i64" ? std::to_string(value.toInteger()) : number(value.toDouble());
}

std::string binding(const QString& caption)
{
    auto matches = fields(caption);
    if (!matches.hasNext())
        return quote(caption);
    QString value;
    qsizetype start = 0;
    const auto append = [&](QString part) {
        value += part.replace(u'{', QStringLiteral("{{")).replace(u'}', QStringLiteral("}}"));
    };
    while (matches.hasNext()) {
        const auto match = matches.next();
        append(caption.sliced(start, match.capturedStart() - start));
        value += match.captured();
        start = match.capturedEnd();
    }
    append(caption.sliced(start));
    return '$' + quote(value);
}

std::expected<Node, QString> decodeNode(const QJsonObject& object, int depth)
{
    if (depth > 32 || !object["id"].isString() || !object["kind"].isString())
        return std::unexpected(QStringLiteral("A widget needs an ID and kind. Nesting may be at most 32 levels."));
    Node node = widget(object["kind"].toString(), object["id"].toString());
    for (const auto& [key, field] : std::initializer_list<std::pair<const char*, QString*>>{
        {"caption", &node.caption}, {"tooltip", &node.tooltip}, {"style", &node.style}, {"enabledFrom", &node.enabledFrom},
        {"styleFrom", &node.styleFrom}, {"alignment", &node.alignment}, {"component", &node.component}, {"previewComponent", &node.previewComponent}}) {
        if (object.contains(key)) {
            if (!object[key].isString())
                return std::unexpected(QStringLiteral("%1 needs a text value for %2.").arg(node.id, key));
            *field = object[key].toString();
        }
    }
    for (const auto& [key, field] : std::initializer_list<std::pair<const char*, double*>>{
        {"width", &node.width}, {"height", &node.height}, {"padding", &node.padding}, {"gap", &node.gap}}) {
        if (object.contains(key)) {
            if (!object[key].isDouble())
                return std::unexpected(QStringLiteral("%1 needs a number for %2.").arg(node.id, key));
            *field = object[key].toDouble();
        }
    }
    if (object.contains("previewCount")) {
        node.previewCount = object["previewCount"].toInt(-1);
        if (node.previewCount < 0 || node.previewCount > 20)
            return std::unexpected(QStringLiteral("%1 needs 0–20 sample rows.").arg(node.id));
    }
    if (object.contains("columns")) {
        node.columns = object["columns"].toInt(-1);
        if (node.columns < 1 || node.columns > 32)
            return std::unexpected(QStringLiteral("%1 needs 1–32 columns.").arg(node.id));
    }
    if (object.contains("enabled")) {
        if (!object["enabled"].isBool())
            return std::unexpected(QStringLiteral("%1 needs a Boolean enabled value.").arg(node.id));
        node.enabled = object["enabled"].toBool();
    }
    if (object.contains("arguments")) {
        if (!object["arguments"].isObject())
            return std::unexpected(QStringLiteral("%1 needs named component arguments.").arg(node.id));
        node.arguments = object["arguments"].toObject();
    }
    if (object.contains("children") && !object["children"].isArray())
        return std::unexpected(QStringLiteral("%1 needs a list of child widgets.").arg(node.id));
    for (const auto& child : object["children"].toArray()) {
        auto decoded = decodeNode(child.toObject(), depth + 1);
        if (!decoded)
            return std::unexpected(decoded.error());
        node.children.push_back(std::move(*decoded));
    }
    return node;
}

QJsonObject encodeNode(const Node& node)
{
    QJsonObject result{{"id", node.id}, {"kind", node.kind}};
    for (const auto& [key, value] : std::initializer_list<std::pair<const char*, QString>>{
        {"caption", node.caption}, {"tooltip", node.tooltip}, {"style", node.style}, {"enabledFrom", node.enabledFrom},
        {"styleFrom", node.styleFrom}, {"component", node.component}, {"previewComponent", node.previewComponent}})
        if (!value.isEmpty())
            result[key] = value;
    if (node.alignment != "stretch") result["alignment"] = node.alignment;
    if (!node.enabled) result["enabled"] = false;
    if (node.previewCount != 3) result["previewCount"] = node.previewCount;
    if (!node.arguments.isEmpty()) result["arguments"] = node.arguments;
    const auto defaults = widget(node.kind, {});
    if (node.width != defaults.width) result["width"] = node.width;
    if (node.height != defaults.height) result["height"] = node.height;
    if (node.padding != defaults.padding) result["padding"] = node.padding;
    if (node.gap != defaults.gap) result["gap"] = node.gap;
    if (node.columns != defaults.columns) result["columns"] = node.columns;
    if (!node.children.empty()) {
        QJsonArray children;
        for (const auto& child : node.children)
            children.append(encodeNode(child));
        result["children"] = children;
    }
    return result;
}

} // namespace

QStringList widgetKinds()
{
    return {"Panel", "VBox", "HBox", "Grid", "Scroll", "Heading", "Label", "Button", "Item", "Icon",
        "Slider", "Checkbox", "Textbox", "Component"};
}

QSet<QString> skinStyles(const flow::data::File& file)
{
    QSet<QString> result;
    for (const auto& table : file.tables) {
        if (std::ranges::find(table.columns, QStringLiteral("skin"), &data::Column::name) == table.columns.end() ||
            std::ranges::find(table.columns, QStringLiteral("state"), &data::Column::name) == table.columns.end())
            continue;
        const auto column = std::ranges::find_if(table.columns, [](const data::Column& field) {
            return field.name == "part" || field.name == "role";
        });
        if (column != table.columns.end())
            for (const auto& row : table.rows)
                result.insert(row.value(column - table.columns.begin()));
    }
    return result;
}

bool container(const QString& kind)
{
    return kind == "Panel" || kind == "VBox" || kind == "HBox" || kind == "Grid" || kind == "Scroll" || kind == "Item";
}

Node widget(const QString& kind, const QString& id)
{
    Node node{id, kind};
    if (kind == "Panel") { node.width = 390; node.padding = 24; node.gap = 10; }
    else if (kind == "Scroll") { node.height = 180; node.gap = 6; }
    else if (kind == "VBox" || kind == "HBox" || kind == "Grid") {
        node.gap = kind == "HBox" ? 9 : 8;
        node.columns = kind == "Grid" ? 2 : 1;
    } else if (kind == "Item") { node.height = 44; node.gap = 6; }
    else if (kind == "Icon") { node.height = 26; node.width = 26; }
    else if (kind == "Heading") node.height = 44;
    else if (kind == "Label") node.height = 25;
    else if (kind == "Button") node.height = 42;
    else if (kind == "Textbox") node.height = 38;
    else if (kind == "Checkbox" || kind == "Slider") node.height = 36;
    return node;
}

File example(const QString& id, const QString& module)
{
    auto panel = widget("Panel", "panel");
    auto content = widget("VBox", "content");
    auto heading = widget("Heading", "heading");
    heading.caption = QStringLiteral("Menu");
    auto button = widget("Button", "continue");
    button.caption = QStringLiteral("Continue");
    content.children = {std::move(heading), std::move(button)};
    panel.children.push_back(std::move(content));
    return {id, module, {{"Layout", false, {}, std::move(panel)}}};
}

std::expected<File, QString> read(const QString& path)
{
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly))
        return std::unexpected(source.errorString());
    QJsonParseError error;
    const auto object = QJsonDocument::fromJson(source.readAll(), &error).object();
    if (error.error != QJsonParseError::NoError)
        return std::unexpected(error.errorString());
    if (object["format"] != "flowlang.ui" || object["version"] != 1 || !object["id"].isString() ||
        !object["module"].isString() || !object["templates"].isArray())
        return std::unexpected(QStringLiteral("Invalid or unsupported FlowLang UI file."));
    File file{object["id"].toString(), object["module"].toString()};
    for (const auto& item : object["templates"].toArray()) {
        const auto entry = item.toObject();
        if (!entry["name"].isString() || !entry["root"].isObject() ||
            (entry.contains("inputs") && !entry["inputs"].isArray()) ||
            (entry.contains("component") && !entry["component"].isBool()))
            return std::unexpected(QStringLiteral("A UI template needs a name, root widget, and optional inputs."));
        Template layout{entry["name"].toString(), entry["component"].toBool()};
        for (const auto& argument : entry["inputs"].toArray()) {
            const auto field = argument.toObject();
            if (!field["name"].isString() || !field["type"].isString())
                return std::unexpected(QStringLiteral("%1 needs named, typed inputs.").arg(layout.name));
            layout.inputs.push_back({field["name"].toString(), field["type"].toString(), field["default"], field["preview"], field["previewTranslation"].toString()});
        }
        auto root = decodeNode(entry["root"].toObject(), 0);
        if (!root)
            return std::unexpected(QStringLiteral("%1 · %2").arg(layout.name, root.error()));
        layout.root = std::move(*root);
        file.templates.push_back(std::move(layout));
    }
    return file;
}

std::expected<void, QString> write(const QString& path, const File& file)
{
    QJsonArray templates;
    for (const auto& layout : file.templates) {
        QJsonArray inputs;
        for (const auto& input : layout.inputs) {
            QJsonObject entry{{"name", input.name}, {"type", input.type}};
            if (!input.defaultValue.isUndefined())
                entry["default"] = input.defaultValue;
            if (!input.previewValue.isUndefined())
                entry["preview"] = input.previewValue;
            if (!input.previewTranslation.isEmpty())
                entry["previewTranslation"] = input.previewTranslation;
            inputs.append(entry);
        }
        templates.append(QJsonObject{{"name", layout.name}, {"component", layout.component},
            {"inputs", inputs}, {"root", encodeNode(layout.root)}});
    }
    return storage::writeBytes(path, QJsonDocument(QJsonObject{{"format", "flowlang.ui"}, {"version", 1},
        {"id", file.id}, {"module", file.module}, {"templates", templates}}).toJson());
}

std::expected<Document, QString> compile(const File& file, const QSet<QString>& styles)
{
    if (file.id.isEmpty() || !identifier(file.module) || file.templates.empty())
        return std::unexpected(QStringLiteral("Give the UI file a valid module name and at least one template."));
    QHash<QString, const Template*> templates;
    for (const auto& layout : file.templates) {
        if (!identifier(layout.name) || templates.contains(layout.name))
            return std::unexpected(QStringLiteral("Template names must be distinct valid identifiers."));
        templates[layout.name] = &layout;
    }
    QHash<QString, QSet<QString>> dependencies;
    Document result{file.id.toStdString(), {}, SheetKind::Module, file.module.toStdString()};
    result.importedModules = {"GameUI"};
    result.generatedData = true;
    const std::string nodes = "List<GameUI.Node>";
    for (const auto& layout : file.templates) {
        QHash<QString, QString> inputs;
        Routine routine{layout.name.toStdString(), {}, nodes, {}};
        routine.nativeCategory = layout.component ? "Components" : "Layouts";
        if (layout.component) {
            routine.parameters.push_back({"instanceId", Type::String});
            routine.parameters.push_back({"parentId", Type::String});
        }
        bool optional = false;
        for (const auto& input : layout.inputs) {
            if (!identifier(input.name) || !supported(input.type) || inputs.contains(input.name) ||
                input.name == "instanceId" || input.name == "parentId" || input.name.startsWith("_ui"))
                return std::unexpected(QStringLiteral("%1 · Invalid or duplicate input %2.").arg(layout.name, input.name));
            if (!input.previewValue.isUndefined() && !accepts(input.type, input.previewValue))
                return std::unexpected(QStringLiteral("%1 · Preview for %2 needs type %3.").arg(layout.name, input.name, input.type));
            if (!input.previewTranslation.isEmpty() && (input.type != "string" ||
                input.previewTranslation.count('.') < 2))
                return std::unexpected(QStringLiteral("%1 · %2 needs a string input and a Module.Table.key for its preview translation.")
                    .arg(layout.name, input.name));
            inputs[input.name] = input.type;
            Parameter parameter{input.name.toStdString(), *builtinType(input.type.toStdString())};
            if (!input.defaultValue.isUndefined()) {
                if (!accepts(input.type, input.defaultValue))
                    return std::unexpected(QStringLiteral("%1 · Default for %2 needs type %3.").arg(layout.name, input.name, input.type));
                parameter.initializer = literal(input.defaultValue, input.type);
                optional = true;
            } else if (optional) {
                return std::unexpected(QStringLiteral("%1 · Required inputs must come before defaulted inputs.").arg(layout.name));
            }
            routine.parameters.push_back(std::move(parameter));
        }
        std::vector<Block> body;
        const auto newBlock = [sequence = 0u](BlockContent content, std::vector<Block> children = {}) mutable {
            return Block{"ui-" + std::to_string(sequence++), std::move(content), std::move(children)};
        };
        auto block = newBlock;
        body.push_back(block(Local{{"_uiNodes", nodes, "List()"}}));
        QSet<QString> ids;
        const auto emitNode = [&](const auto& self, const Node& node, const std::string& parent, bool root)
            -> std::expected<void, QString> {
            const auto fail = [&](const QString& message) {
                return std::unexpected(QStringLiteral("%1 · %2 · %3").arg(layout.name, node.id, message));
            };
            static const QRegularExpression idPattern(QStringLiteral("^[A-Za-z_][A-Za-z0-9_-]*$"));
            if (!idPattern.match(node.id).hasMatch() || ids.contains(node.id))
                return fail(QStringLiteral("Widget IDs must be distinct, and may use letters, numbers, underscores and hyphens."));
            ids.insert(node.id);
            if (!widgetKinds().contains(node.kind) || (!container(node.kind) && !node.children.empty()))
                return fail(QStringLiteral("Choose a valid widget kind. Only containers can have children."));
            for (const auto value : {node.width, node.height, node.padding, node.gap})
                if (!std::isfinite(value) || value < 0 || value > 8192)
                    return fail(QStringLiteral("Dimensions, padding, and gaps must be between 0 and 8192."));
            if (!QStringList{"stretch", "left", "center", "right"}.contains(node.alignment))
                return fail(QStringLiteral("Choose stretch, left, center, or right alignment."));
            if (!node.previewComponent.isEmpty()) {
                const auto* sample = templates.value(node.previewComponent);
                if (!container(node.kind) || !sample || !sample->component)
                    return fail(QStringLiteral("Choose a component to preview inside this container."));
            }
            if (!node.style.isEmpty() && !styles.contains(node.style))
                return fail(QStringLiteral("Unknown style %1.").arg(node.style));
            if (!node.styleFrom.isEmpty() && inputs.value(node.styleFrom) != "string")
                return fail(QStringLiteral("Style binding %1 needs a string input.").arg(node.styleFrom));
            if (!node.enabledFrom.isEmpty() && inputs.value(node.enabledFrom) != "bool")
                return fail(QStringLiteral("Enabled binding %1 needs a bool input.").arg(node.enabledFrom));
            const auto id = layout.component ? (root ? "instanceId" : "Text.Concat(instanceId, " + quote('-' + node.id) + ")") :
                quote(node.id);
            if (node.kind == "Component") {
                const auto* component = templates.value(node.component);
                if (!component || !component->component)
                    return fail(QStringLiteral("Choose a component from this UI file."));
                dependencies[layout.name].insert(component->name);
                std::string call = component->name.toStdString() + "(" + id + ", " + parent;
                for (const auto& input : component->inputs) {
                    auto value = node.arguments.value(input.name);
                    if (value.isUndefined()) {
                        if (input.defaultValue.isUndefined())
                            return fail(QStringLiteral("Missing component input %1 (%2).").arg(input.name, input.type));
                        value = input.defaultValue;
                    }
                    std::string expression;
                    if (value.isObject() && value.toObject().size() == 1 && value.toObject()["input"].isString()) {
                        const auto reference = value.toObject()["input"].toString();
                        if (inputs.value(reference) != input.type)
                            return fail(QStringLiteral("Component input %1 requires a binding of type %2.").arg(input.name, input.type));
                        expression = reference.toStdString();
                    } else {
                        if (!accepts(input.type, value))
                            return fail(QStringLiteral("Component input %1 requires type %2.").arg(input.name, input.type));
                        expression = literal(value, input.type);
                    }
                    call += ", " + expression;
                }
                for (const auto& name : node.arguments.keys())
                    if (std::ranges::find(component->inputs, name, &Input::name) == component->inputs.end())
                        return fail(QStringLiteral("Unknown component input %1.").arg(name));
                body.push_back(block(Local{{"_uiInstance" + std::to_string(ids.size()), nodes, call + ')'}}));
                body.push_back(block(ForEach{"_uiInstance" + std::to_string(ids.size()), "_uiChild", {}},
                    {block(CollectionUpdate{CollectionOperation::Append, "_uiNodes", {}, "_uiChild"})}));
                return {};
            }
            for (const auto& text : {node.caption, node.tooltip}) {
                auto matches = fields(text);
                while (matches.hasNext()) {
                    const auto field = matches.next().captured(1);
                    if (!inputs.contains(field))
                        return fail(QStringLiteral("Text references missing input %1.").arg(field));
                }
            }
            const std::string enabled = node.enabledFrom.isEmpty() ? (node.enabled ? "true" : "false") : node.enabledFrom.toStdString();
            const auto style = node.styleFrom.isEmpty() ? quote(node.style) : node.styleFrom.toStdString();
            body.push_back(block(CollectionUpdate{CollectionOperation::Append, "_uiNodes", {},
                "GameUI.Node(" + id + ", " + parent + ", GameUI.Kind." + node.kind.toStdString() + ", " + binding(node.caption) +
                ", " + binding(node.tooltip) + ", " + enabled + ", " + number(node.width) + ", " + number(node.height) +
                ", " + number(node.padding) + ", " + number(node.gap) + ", " + std::to_string(node.columns) +
                ", " + style + ", " + quote(node.alignment) + ")"}));
            for (const auto& child : node.children)
                if (auto status = self(self, child, id, false); !status)
                    return status;
            return {};
        };
        if (auto status = emitNode(emitNode, layout.root, layout.component ? "parentId" : "\"\"", true); !status)
            return std::unexpected(status.error());
        body.push_back(block(Return{"_uiNodes"}));
        // IDs in a generated module are unique across all of its layouts.
        const auto qualify = [&](const auto& self, Block& statement) -> void {
            statement.id = layout.name.toStdString() + "-" + statement.id;
            for (auto& child : statement.children) self(self, child);
        };
        for (auto& statement : body) qualify(qualify, statement);
        result.blocks.push_back({"template-" + layout.name.toStdString(), std::move(routine), std::move(body), {}, true});
    }
    QSet<QString> visiting, visited;
    const auto cyclic = [&](const auto& self, const QString& name) -> bool {
        if (visited.contains(name)) return false;
        if (visiting.contains(name)) return true;
        visiting.insert(name);
        for (const auto& child : dependencies.value(name))
            if (self(self, child)) return true;
        visiting.remove(name);
        visited.insert(name);
        return false;
    };
    for (const auto& layout : file.templates)
        if (cyclic(cyclic, layout.name))
            return std::unexpected(QStringLiteral("%1 · Component instances must not reference themselves through another component.").arg(layout.name));
    return result;
}

QString previewText(QString text, const QJsonObject& values)
{
    auto matches = fields(text);
    std::vector<std::tuple<qsizetype, qsizetype, QString>> edits;
    while (matches.hasNext()) {
        const auto match = matches.next();
        const auto value = values.value(match.captured(1));
        if (!value.isUndefined())
            edits.emplace_back(match.capturedStart(), match.capturedLength(),
                value.isString() ? value.toString() : value.toVariant().toString());
    }
    for (auto it = edits.rbegin(); it != edits.rend(); ++it)
        text.replace(std::get<0>(*it), std::get<1>(*it), std::get<2>(*it));
    return text;
}

} // namespace flow::ui
