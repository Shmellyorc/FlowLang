#include "document/data.h"
#include "document/storage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QMap>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <cstdint>
#include <numeric>
#include <utility>

namespace flow::data {
namespace {

constexpr std::array kinds{"Table", "Presets", "Weighted", "Curve", "Grid", "Strings", "Graph", "Atlas", "Animation", "Tilemap", "Room Objects", "Nine Patch"};

bool identifier(const QString& name)
{
    static const QRegularExpression syntax(QStringLiteral("^[a-zA-Z_][a-zA-Z0-9_]*$"));
    return syntax.match(name).hasMatch() && name != "true" && name != "false" &&
        name != "self" && !builtinType(name.toStdString());
}

std::string quote(QString value)
{
    value.replace('\\', "\\\\").replace('"', "\\\"").replace('\n', "\\n").replace('\r', "\\r")
        .replace('\t', "\\t").replace(QChar(0), "\\0");
    return ('"' + value + '"').toStdString();
}

std::string real(double value)
{
    auto result = QString::number(value, 'g', 17);
    if (!result.contains('.') && !result.contains('e'))
        result += ".0";
    return result.toStdString();
}

QString reference(const QString& type)
{
    return type.startsWith('@') ? type.mid(1, type.size() - 1 - qsizetype(type.endsWith('?'))) : QString{};
}

DeclaredType declared(const QString& type)
{
    if (type == "asset" || type == "inputKey" || type == "gamepadButton" || type == "gamepadAxis")
        return Type::String;
    const auto spelling = reference(type);
    if (!spelling.isEmpty())
        return type.endsWith('?') ? "Optional<" + spelling.toStdString() + "Ref>" : spelling.toStdString() + "Ref";
    return builtinType(type.toStdString()).value_or(Type::Void);
}

std::optional<std::size_t> column(const Table& table, const QString& name)
{
    const auto field = std::ranges::find(table.columns, name, &Column::name);
    if (field == table.columns.end())
        return std::nullopt;
    return std::size_t(field - table.columns.begin());
}

std::expected<std::string, QString> literal(const QString& type, const QString& value,
    const QHash<QString, QSet<QString>>& keys, const QString& folder)
{
    if (type.startsWith('@')) {
        const auto target = reference(type);
        const auto available = keys.constFind(target);
        if (available == keys.cend())
            return std::unexpected(QStringLiteral("Unknown table %1.").arg(target));
        if (value.isEmpty() && type.endsWith('?'))
            return "None()";
        if (!available->contains(value))
            return std::unexpected(QStringLiteral("%1 has no row with key %2.").arg(target, value));
        const auto ref = target.toStdString() + "Ref(" + quote(value) + ")";
        return type.endsWith('?') ? "Some(" + ref + ")" : ref;
    }
    if (type == "asset" && !folder.isEmpty()) {
        const auto path = QDir::cleanPath(value);
        if (value.isEmpty() || QDir::isAbsolutePath(path) || path == ".." || path.startsWith("../") ||
            !QFileInfo(QDir(folder).filePath(path)).isFile())
            return std::unexpected(QStringLiteral("Choose a file inside the project."));
    }
    const auto choices = inputChoices(type);
    if (!choices.isEmpty() && !value.isEmpty() && !choices.contains(value))
        return std::unexpected(QStringLiteral("Unknown %1 binding %2.").arg(type, value));
    const auto scalar = std::get<Type>(declared(type));
    if (scalar == Type::String)
        return quote(value);
    if (scalar == Type::Boolean && (value == "true" || value == "false"))
        return value.toStdString();
    bool ok = false;
    if (scalar == Type::F32 || scalar == Type::F64) {
        const auto number = value.toDouble(&ok);
        if (ok && std::isfinite(number) &&
            (scalar == Type::F64 || (std::isfinite(float(number)) && (float(number) != 0 || number == 0))))
            return real(number);
    } else if (scalar >= Type::U8 && scalar <= Type::U64) {
        const auto number = value.toULongLong(&ok);
        const auto max = scalar == Type::U8 ? UINT8_MAX : scalar == Type::U16 ? UINT16_MAX :
            scalar == Type::U32 ? UINT32_MAX : UINT64_MAX;
        if (ok && number <= max)
            return std::to_string(number);
    } else if (scalar == Type::Integer || (scalar >= Type::I8 && scalar <= Type::I32)) {
        const auto number = value.toLongLong(&ok);
        const auto max = scalar == Type::I8 ? INT8_MAX : scalar == Type::I16 ? INT16_MAX :
            scalar == Type::I32 ? INT32_MAX : INT64_MAX;
        if (ok && number >= -max - 1 && number <= max)
            return std::to_string(number);
    }
    return std::unexpected(QStringLiteral("Expected a %1 value.").arg(type));
}

struct Module {
    Document document;
    std::size_t next = 0;
    std::string category;

    Block block(BlockContent content, std::vector<Block> children = {}, bool exported = false)
    {
        return {"data-" + std::to_string(next++), std::move(content), std::move(children), {}, exported};
    }

    Block result(std::string expression)
    {
        return block(Return{std::move(expression)});
    }

    void routine(std::string name, DeclaredType resultType, std::vector<Parameter> parameters,
                 std::vector<Block> body, bool exported = true)
    {
        Routine routine{std::move(name), {}, std::move(resultType), std::move(parameters)};
        routine.nativeCategory = category;
        document.blocks.push_back(block(std::move(routine), std::move(body), exported));
    }

    Block branch(std::string test, std::vector<Block> yes)
    {
        return block(If{std::move(test)}, std::move(yes));
    }
};

using Body = std::vector<Block>;

Body split(Module& module, std::string test, Body yes, Body no)
{
    Body result;
    result.push_back(module.branch(std::move(test), std::move(yes)));
    result.push_back(module.block(Else{}, std::move(no)));
    return result;
}

// Emit ordered searches once at build time. The generated program contains the
// keys and row constructors, and never needs to load or decode the source grid.
template<class Decision, class Leaf>
Body ordered(Module& module, const std::vector<std::size_t>& order, std::size_t first, std::size_t last,
             const Decision& decision, const Leaf& leaf)
{
    if (last - first == 1)
        return leaf(order[first]);
    const auto middle = first + (last - first) / 2;
    return split(module, decision(order[middle]),
        ordered(module, order, first, middle, decision, leaf),
        ordered(module, order, middle, last, decision, leaf));
}

QStringList placeholders(const QString& value)
{
    static const QRegularExpression token(QStringLiteral("(?<!\\{)\\{([a-zA-Z_][a-zA-Z0-9_]*)\\}(?!\\})"));
    QStringList names;
    auto matches = token.globalMatch(value);
    while (matches.hasNext())
        names.append(matches.next().captured(1));
    std::ranges::sort(names);
    names.removeDuplicates();
    return names;
}

std::expected<void, QString> validateVisuals(const Table& table, const File& file, const QString& folder)
{
    using enum Kind;
    const auto field = [&](const QString& name, const QString& type) {
        const auto index = column(table, name);
        return index && table.columns[*index].type == type ? index : std::nullopt;
    };
    const auto frameReference = [&](const QString& name) {
        const auto index = column(table, name);
        if (!index || table.columns[*index].type.endsWith('?'))
            return false;
        const auto atlas = std::ranges::find(file.tables, reference(table.columns[*index].type), &Table::name);
        return atlas != file.tables.end() && atlas->kind == Atlas;
    };
    if (table.kind == Animation) {
        if (!field("clip", "string") || !field("seconds", "f64") || !field("loop", "bool") ||
            !frameReference("frame"))
            return std::unexpected(QStringLiteral("Animation needs clip (string), seconds (f64), loop (bool), and frame (a reference to an Atlas table)."));
    } else if (table.kind == Tilemap) {
        if (!frameReference("tile"))
            return std::unexpected(QStringLiteral("Tilemap needs a tile column referencing an Atlas table."));
        if (table.projection.width < 1 || table.projection.height < 1)
            return std::unexpected(QStringLiteral("Tile width and height must be positive."));
        const auto layer = field("layer", "string");
        if ((!table.layers.empty() || column(table, "layer")) && (!layer || table.layers.empty()))
            return std::unexpected(QStringLiteral("A layered tilemap needs a string layer column and named layers."));
        QSet<QString> names;
        for (const auto& layer : table.layers) {
            if (layer.name.trimmed().isEmpty() || names.contains(layer.name))
                return std::unexpected(QStringLiteral("Use distinct, nonempty layer names."));
            names.insert(layer.name);
        }
        if (layer)
            for (std::size_t index = 0; index < table.rows.size(); ++index) {
                const auto& name = table.rows[index][qsizetype(*layer)];
                if (!names.contains(name))
                    return std::unexpected(QStringLiteral("Row %1. Unknown layer %2.").arg(index + 1).arg(name));
            }
        if (table.projection.room.isEmpty() != table.projection.objects.isEmpty() ||
            (!table.projection.room.isEmpty() && !roomObjects(file, table)))
            return std::unexpected(QStringLiteral("Link a room name and a Room Objects table together in Tilemap Settings."));
    } else if (table.kind == RoomObjects) {
        const auto kind = field("kind", "string");
        const auto room = field("room", "string");
        const auto width = field("width", "f64");
        const auto height = field("height", "f64");
        const auto destination = field("targetSpawn", '@' + table.name + '?');
        if (!kind || !room || !width || !height || !destination ||
            !field("x", "i64") || !field("y", "i64"))
            return std::unexpected(QStringLiteral("Room Objects needs room, kind, x, y, width, height, and an optional targetSpawn reference to this table."));
        const auto key = *column(table, table.key);
        QHash<QString, const QStringList*> objects;
        for (const auto& row : table.rows)
            objects.insert(row[qsizetype(key)], &row);
        for (std::size_t index = 0; index < table.rows.size(); ++index) {
            const auto& row = table.rows[index];
            const auto& type = row[qsizetype(*kind)];
            const auto& name = row[qsizetype(*room)];
            const auto& target = row[qsizetype(*destination)];
            const auto invalid = [&](const QString& error) {
                return std::unexpected(QStringLiteral("Row %1. %2").arg(index + 1).arg(error));
            };
            if (name.trimmed().isEmpty())
                return invalid(QStringLiteral("Enter a room name."));
            if (type != "spawn" && type != "door" && type != "pickup" && type != "zone")
                return invalid(QStringLiteral("Choose spawn, door, pickup, or zone."));
            if (!(row[qsizetype(*width)].toDouble() > 0) || !(row[qsizetype(*height)].toDouble() > 0))
                return invalid(QStringLiteral("Enter positive object width and height."));
            if (type == "door") {
                const auto* spawn = objects.value(target);
                if (!spawn || (*spawn)[qsizetype(*kind)] != "spawn")
                    return invalid(QStringLiteral("Door %1 must reference an existing spawn point (%2).")
                        .arg(row[qsizetype(key)], target.isEmpty() ? QStringLiteral("none selected") : target));
            } else if (!target.isEmpty()) {
                return invalid(QStringLiteral("Target spawn is only available on doors."));
            }
        }
    } else if (table.kind == Atlas || table.kind == NinePatch) {
        const bool patch = table.kind == NinePatch;
        const auto asset = field(patch ? "atlas" : "asset", "asset");
        const auto sliceLeft = patch ? field("left", "i32") : std::nullopt;
        const auto sliceTop = patch ? field("top", "i32") : std::nullopt;
        const auto sliceRight = patch ? field("right", "i32") : std::nullopt;
        const auto sliceBottom = patch ? field("bottom", "i32") : std::nullopt;
        if (patch && (!sliceLeft || !sliceTop || !sliceRight || !sliceBottom))
            return std::unexpected(QStringLiteral("Nine Patch needs left, top, right, and bottom slice margins (i32)."));
        const auto x = field("x", "i32");
        const auto y = field("y", "i32");
        const auto width = field("width", "i32");
        const auto height = field("height", "i32");
        if (!asset || !x || !y || !width || !height)
            return std::unexpected(patch ? QStringLiteral("Nine Patch needs atlas (asset), x, y, width and height (i32).") :
                QStringLiteral("Atlas needs asset (asset), x, y, width and height (i32)."));
        QHash<QString, QSize> sizes;
        for (std::size_t index = 0; index < table.rows.size(); ++index) {
            const auto& row = table.rows[index];
            const auto number = [&](std::size_t column) { return row[qsizetype(column)].toInt(); };
            const auto left = number(*x), top = number(*y), w = number(*width), h = number(*height);
            if (left < 0 || top < 0 || w <= 0 || h <= 0)
                return std::unexpected(QStringLiteral("Row %1 must have a nonnegative origin and positive frame dimensions.").arg(index + 1));
            if (patch) {
                const auto l = number(*sliceLeft), t = number(*sliceTop), r = number(*sliceRight), b = number(*sliceBottom);
                if (l < 0 || t < 0 || r < 0 || b < 0 || qint64(l) + r >= w || qint64(t) + b >= h)
                    return std::unexpected(QStringLiteral("Row %1. Slice margins must leave a positive center inside the source rectangle.").arg(index + 1));
            }
            if (folder.isEmpty())
                continue;
            const auto& path = row[qsizetype(*asset)];
            // The general asset validator reports missing and out-of-project paths.
            if (const auto valid = literal("asset", path, {}, folder); !valid)
                return std::unexpected(QStringLiteral("Row %1, asset. %2").arg(index + 1).arg(valid.error()));
            if (!sizes.contains(path)) {
                QImageReader reader(QDir(folder).filePath(path));
                sizes.insert(path, reader.size());
            }
            const auto size = sizes.value(path);
            if (!size.isValid())
                return std::unexpected(QStringLiteral("Row %1, asset. Could not read image %2.").arg(index + 1).arg(path));
            if (qint64(left) + w > size.width() || qint64(top) + h > size.height())
                return std::unexpected(QStringLiteral("Row %1 frame extends beyond %2 (%3 × %4).")
                    .arg(index + 1).arg(path).arg(size.width()).arg(size.height()));
        }
    }
    return {};
}

void addGroups(Module& module, const std::string& name, const DeclaredType& optional,
    const QMap<QString, std::vector<std::size_t>>& groups, const std::function<Body(std::size_t)>& at,
    const char* selector)
{
    Body count;
    Body indexed;
    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        const auto condition = std::string(selector) + " == " + quote(it.key());
        const auto& rows = it.value();
        count.push_back(module.branch(condition, {module.result(std::to_string(rows.size()))}));
        if (rows.empty())
            continue;
        std::vector<std::size_t> offsets(rows.size());
        std::iota(offsets.begin(), offsets.end(), 0);
        indexed.push_back(module.branch(condition + " && index >= 0 && index < " + std::to_string(rows.size()),
            ordered(module, offsets, 0, offsets.size(), [](std::size_t offset) {
                return "index < " + std::to_string(offset);
            }, [&](std::size_t offset) { return at(rows[offset]); })));
    }
    count.push_back(module.result("0"));
    indexed.push_back(module.result("None()"));
    const auto add = [&](const std::string& suffix, DeclaredType type, std::vector<Parameter> parameters, Body body) {
        module.routine(name + suffix, std::move(type), std::move(parameters), std::move(body));
        auto& choices = std::get<Routine>(module.document.blocks.back().content).firstArgumentChoices;
        for (const auto& key : groups.keys())
            choices.push_back(quote(key));
    };
    add("Count", Type::Integer, {{selector, Type::String}}, std::move(count));
    add("At", optional, {{selector, Type::String}, {"index", Type::Integer}}, std::move(indexed));
}

struct CollisionTile {
    double x, y;
};

void addCollision(Module& module, const Table& table, const std::string& name, std::vector<CollisionTile> cells)
{
    const double halfWidth = table.projection.width / 2.0;
    const double halfHeight = table.projection.height / 2.0;
    const auto overlap = [](std::string_view low, std::string_view high, double min, double max) {
        return std::string(low) + " < " + real(max) + " && " + std::string(high) + " > " + real(min);
    };
    const auto gather = [&](const auto& self, auto first, auto last) -> Block {
        const auto span = std::ranges::subrange(first, last);
        const auto xs = std::ranges::minmax_element(span, {}, &CollisionTile::x);
        const auto ys = std::ranges::minmax_element(span, {}, &CollisionTile::y);
        auto test = overlap("left", "right", xs.min->x - halfWidth, xs.max->x + halfWidth) + " && " +
            overlap("top", "bottom", ys.min->y - halfHeight, ys.max->y + halfHeight);
        if (last - first == 1) {
            if (table.projection.isometric) {
                const auto a = first->x / halfWidth + first->y / halfHeight;
                const auto b = first->x / halfWidth - first->y / halfHeight;
                test += " && " + overlap("diagonalMin", "diagonalMax", a - 1, a + 1) +
                    " && " + overlap("otherMin", "otherMax", b - 1, b + 1);
            }
            return module.branch(std::move(test), {module.result("true")});
        }
        const auto middle = first + (last - first) / 2;
        const bool splitX = xs.max->x - xs.min->x >= ys.max->y - ys.min->y;
        std::ranges::nth_element(first, middle, last, {}, splitX ? &CollisionTile::x : &CollisionTile::y);
        return module.branch(std::move(test), {self(self, first, middle), self(self, middle, last)});
    };
    Body body;
    if (!cells.empty()) {
        body.push_back(module.branch("left >= right || top >= bottom", {module.result("false")}));
        if (table.projection.isometric) {
            const auto w = real(halfWidth), h = real(halfHeight);
            for (const auto& [variable, expression] : std::vector<std::pair<std::string, std::string>>{
                    {"diagonalMin", "left / " + w + " + top / " + h},
                    {"diagonalMax", "right / " + w + " + bottom / " + h},
                    {"otherMin", "left / " + w + " - bottom / " + h},
                    {"otherMax", "right / " + w + " - top / " + h}})
                body.push_back(module.block(Local{{variable, Type::F64, expression}}));
        }
        body.push_back(gather(gather, cells.begin(), cells.end()));
    }
    body.push_back(module.result("false"));
    module.routine("Blocked" + name, Type::Boolean,
        {{"left", Type::F64}, {"top", Type::F64}, {"right", Type::F64}, {"bottom", Type::F64}},
        std::move(body));
}

std::expected<void, QString> generate(Module& module, const Table& table, std::size_t tableIndex,
    const QHash<QString, QSet<QString>>& keys, const QString& folder)
{
    const auto name = table.name.toStdString();
    module.category = name;
    const auto type = table.rowType.toStdString();
    const auto optional = "Optional<" + type + ">";
    const auto key = *column(table, table.key);
    Record record{type, true, {}};
    for (const auto& field : table.columns)
        record.fields.push_back({field.name.toStdString(), declared(field.type)});
    module.document.blocks.push_back(module.block(std::move(record), {}, true));
    module.document.blocks.push_back(module.block(Record{name + "Ref", true, {{"key", Type::String}}}, {}, true));

    const auto rowCall = [tableIndex](std::size_t row) {
        return "_DataRow" + std::to_string(tableIndex) + "_" + std::to_string(row);
    };
    for (std::size_t row = 0; row < table.rows.size(); ++row) {
        auto constructor = type + "(";
        for (std::size_t field = 0; field < table.columns.size(); ++field) {
            auto value = literal(table.columns[field].type, table.rows[row][qsizetype(field)], keys, folder);
            if (!value)
                return std::unexpected(QStringLiteral("Row %1, %2. %3").arg(row + 1).arg(table.columns[field].name, value.error()));
            if (field)
                constructor += ", ";
            constructor += *value;
        }
        module.routine(rowCall(row), type, {}, {module.result(constructor + ")")}, false);
    }
    const auto some = [&](std::size_t row) { return "Some(" + rowCall(row) + "())"; };
    std::vector<std::size_t> order(table.rows.size());
    std::iota(order.begin(), order.end(), 0);
    const auto keyAt = [&](std::size_t row) { return table.rows[row][qsizetype(key)]; };
    const auto byteOrder = [&](std::size_t a, std::size_t b) { return keyAt(a).toUtf8() < keyAt(b).toUtf8(); };
    const auto emptyResult = [&] { return Body{module.result("None()")}; };
    const auto at = [&](std::size_t row) { return Body{module.result(some(row))}; };
    module.routine(name + "Count", Type::Integer, {}, {module.result(std::to_string(order.size()))});
    Body indexed = emptyResult();
    if (!order.empty()) {
        indexed = ordered(module, order, 0, order.size(),
            [](std::size_t row) { return "index < " + std::to_string(row); }, at);
        indexed = split(module, "index >= 0 && index < " + std::to_string(order.size()), std::move(indexed), emptyResult());
    }
    module.routine(name + "At", optional, {{"index", Type::Integer}}, std::move(indexed));

    std::ranges::sort(order, byteOrder);
    auto find = order.empty() ? emptyResult() : ordered(module, order, 0, order.size(),
        [&](std::size_t row) { return "Text.Compare(key, " + quote(keyAt(row)) + ") < 0"; },
        [&](std::size_t row) { return split(module, "key == " + quote(keyAt(row)), at(row), emptyResult()); });
    module.routine("Find" + name, optional, {{"key", Type::String}}, std::move(find));
    auto& keyChoices = std::get<Routine>(module.document.blocks.back().content).firstArgumentChoices;
    for (const auto row : order)
        keyChoices.push_back(quote(keyAt(row)));
    module.routine("Resolve" + name, optional, {{"reference", name + "Ref"}}, {module.result("Find" + name + "(reference.key)")});

    if (table.kind == Kind::Weighted) {
        const auto weight = column(table, QStringLiteral("weight"));
        if (!weight || table.columns[*weight].type != "f64")
            return std::unexpected(QStringLiteral("Weighted tables need a weight column of type f64."));
        std::vector<double> lower(table.rows.size());
        std::vector<std::size_t> picks;
        double sum = 0;
        for (std::size_t row = 0; row < table.rows.size(); ++row) {
            const auto value = table.rows[row][qsizetype(*weight)].toDouble();
            const auto next = sum + value;
            if (value < 0 || !std::isfinite(next) || (value > 0 && next == sum))
                return std::unexpected(QStringLiteral("Row %1 has an invalid or unrepresentable weight.").arg(row + 1));
            if (value > 0)
                picks.push_back(row);
            lower[row] = sum;
            sum = next;
        }
        Body pick = emptyResult();
        if (!picks.empty()) {
            pick = ordered(module, picks, 0, picks.size(),
                [&](std::size_t row) { return "unit < " + real(lower[row] / sum); }, at);
            pick = split(module, "unit >= 0.0 && unit < 1.0", std::move(pick), emptyResult());
        }
        module.routine("Pick" + name, optional, {{"unit", Type::F64, "Math.Random()"}}, std::move(pick));
    } else if (table.kind == Kind::Curve || table.kind == Kind::Grid || table.kind == Kind::Tilemap) {
        const bool curve = table.kind == Kind::Curve;
        const auto x = column(table, QStringLiteral("x"));
        const auto y = column(table, QStringLiteral("y"));
        const auto axis = curve ? "f64" : "i64";
        if (!x || !y || table.columns[*x].type != axis || table.columns[*y].type != axis)
            return std::unexpected(QStringLiteral("Add x and y columns of type %1.").arg(QString::fromLatin1(axis)));
        if (curve) {
            const auto point = [&](std::size_t row, std::size_t axis) { return table.rows[row][qsizetype(axis)].toDouble(); };
            std::ranges::sort(order, [&](auto a, auto b) { return point(a, *x) < point(b, *x); });
            for (std::size_t i = 1; i < order.size(); ++i) {
                const auto span = point(order[i], *x) - point(order[i - 1], *x);
                if (span <= 0 || !std::isfinite(span))
                    return std::unexpected(QStringLiteral("Curve points need distinct x values with a finite span."));
            }
            Body sample = emptyResult();
            if (!order.empty()) {
                std::vector<std::size_t> segments(order.size());
                std::iota(segments.begin(), segments.end(), 0);
                const auto xAt = [&](std::size_t index) { return real(point(order[index], *x)); };
                const auto yAt = [&](std::size_t index) { return real(point(order[index], *y)); };
                sample = ordered(module, segments, 0, segments.size(), [&](std::size_t index) {
                    return "position <= " + xAt(index - 1);
                }, [&](std::size_t index) {
                    if (index == 0)
                        return Body{module.result("Some(" + yAt(index) + ")")};
                    const auto width = real(point(order[index], *x) - point(order[index - 1], *x));
                    Body body{module.block(Local{{"t", Type::F64, "clamp((position - " + xAt(index - 1) + ") / " +
                        width + ", 0.0, 1.0)"}}, {})};
                    body.push_back(module.result("Some((1.0 - t) * " + yAt(index - 1) + " + t * " + yAt(index) + ")"));
                    return body;
                });
            }
            module.routine("Sample" + name, std::string("Optional<f64>"), {{"position", Type::F64}}, std::move(sample));
        } else {
            const auto coords = [&](std::size_t row) {
                return std::pair{table.rows[row][qsizetype(*x)].toLongLong(), table.rows[row][qsizetype(*y)].toLongLong()};
            };
            QMap<QString, std::vector<std::size_t>> groups;
            const auto layered = table.kind == Kind::Tilemap ? column(table, "layer") : std::nullopt;
            const auto layers = effectiveLayers(table);
            const auto ground = std::ranges::find(layers, LayerRole::Ground, &TileLayer::role);
            const auto defaultLayer = ground != layers.end() ? ground->name : layers.front().name;
            for (const auto& layer : layers)
                groups[layer.name];
            for (const auto row : order)
                groups[layered ? table.rows[row][qsizetype(*layered)] : defaultLayer].push_back(row);
            const auto test = [&](std::size_t row, bool equal) {
                const auto [a, b] = coords(row);
                const auto coordinates = "x == " + std::to_string(a) + " && y " + (equal ? "== " : "< ") + std::to_string(b);
                return equal ? coordinates : "x < " + std::to_string(a) + " || (" + coordinates + ")";
            };
            const auto lookup = [&](std::vector<std::size_t> sorted) -> std::expected<Body, QString> {
                std::ranges::sort(sorted, [&](auto a, auto b) { return coords(a) < coords(b); });
                if (const auto duplicate = std::ranges::adjacent_find(sorted, [&](auto a, auto b) { return coords(a) == coords(b); });
                    duplicate != sorted.end())
                    return std::unexpected(QStringLiteral("Row %1. Multiple rows use the same coordinates in this layer.").arg(*duplicate + 1));
                return sorted.empty() ? emptyResult() : ordered(module, sorted, 0, sorted.size(),
                    [&](std::size_t row) { return test(row, false); },
                    [&](std::size_t row) { return split(module, test(row, true), at(row), emptyResult()); });
            };
            if (table.kind == Kind::Grid) {
                auto cells = lookup(groups.value(defaultLayer));
                if (!cells)
                    return std::unexpected(cells.error());
                module.routine("Cell" + name, optional, {{"x", Type::Integer}, {"y", Type::Integer}}, std::move(*cells));
            } else {
                Body layerLookup;
                for (const auto& layer : layers) {
                    auto cells = lookup(groups.value(layer.name));
                    if (!cells)
                        return std::unexpected(cells.error());
                    layerLookup.push_back(module.branch("layer == " + quote(layer.name), std::move(*cells)));
                }
                layerLookup.push_back(module.result("None()"));
                module.routine("TileOn" + name, optional,
                    {{"layer", Type::String}, {"x", Type::Integer}, {"y", Type::Integer}}, std::move(layerLookup));
                auto& choices = std::get<Routine>(module.document.blocks.back().content).firstArgumentChoices;
                for (const auto& layer : layers)
                    choices.push_back(quote(layer.name));
                module.routine("Cell" + name, optional, {{"x", Type::Integer}, {"y", Type::Integer}},
                    {module.result("TileOn" + name + "(" + quote(defaultLayer) + ", x, y)")});
                Body layerNames;
                Body layerRoles;
                for (std::size_t index = 0; index < layers.size(); ++index) {
                    const auto& layer = layers[index];
                    layerNames.push_back(module.branch("index == " + std::to_string(index),
                        {module.result(quote(layer.name))}));
                    layerRoles.push_back(module.branch("layer == " + quote(layer.name),
                        {module.result(quote(layerRoleName(layer.role)))}));
                }
                layerNames.push_back(module.result(quote({})));
                layerRoles.push_back(module.result(quote({})));
                module.routine("LayerCount" + name, Type::Integer, {}, {module.result(std::to_string(layers.size()))});
                module.routine("LayerName" + name, Type::String, {{"index", Type::Integer}}, std::move(layerNames));
                module.routine("LayerRole" + name, Type::String, {{"layer", Type::String}}, std::move(layerRoles));
                auto& roles = std::get<Routine>(module.document.blocks.back().content).firstArgumentChoices;
                for (const auto& layer : layers)
                    roles.push_back(quote(layer.name));
                addGroups(module, "Layer" + name, optional, groups, at, "layer");
                std::vector<CollisionTile> blocked;
                for (const auto& layer : layers)
                    if (layer.role == LayerRole::Collision)
                        for (const auto row : groups.value(layer.name)) {
                            const auto [x, y] = coords(row);
                            const auto px = double(x), py = double(y);
                            blocked.push_back(table.projection.isometric ?
                                CollisionTile{(px - py) * table.projection.width / 2, (px + py) * table.projection.height / 2} :
                                CollisionTile{px * table.projection.width, py * table.projection.height});
                        }
                addCollision(module, table, name, std::move(blocked));
                const auto w = real(table.projection.width);
                const auto h = real(table.projection.height);
                const bool iso = table.projection.isometric;
                const std::vector<Parameter> coordinates{{"x", Type::F64}, {"y", Type::F64}};
                const auto addTransform = [&](const std::string& operation, DeclaredType type, const std::string& expression) {
                    module.routine(operation + name, type, coordinates, {module.result(expression)});
                };
                addTransform("WorldX", Type::F64, iso ? "(x - y) * " + w + " / 2.0" : "x * " + w);
                addTransform("WorldY", Type::F64, iso ? "(x + y) * " + h + " / 2.0" : "y * " + h);
                addTransform("TileX", std::string("Optional<i64>"), "TryConvert.i64(Math.Floor(x / " + w + (iso ? " + y / " + h : "") + " + 0.5))");
                addTransform("TileY", std::string("Optional<i64>"), "TryConvert.i64(Math.Floor(y / " + h + (iso ? " - x / " + w : "") + " + 0.5))");
                module.routine("TileWidth" + name, Type::Integer, {}, {module.result(std::to_string(table.projection.width))});
                module.routine("TileHeight" + name, Type::Integer, {}, {module.result(std::to_string(table.projection.height))});
            }
        }
    } else if (table.kind == Kind::RoomObjects) {
        const auto room = *column(table, "room");
        QMap<QString, std::vector<std::size_t>> rooms;
        for (std::size_t row = 0; row < table.rows.size(); ++row)
            rooms[table.rows[row][qsizetype(room)]].push_back(row);
        addGroups(module, "Room" + name, optional, rooms, at, "room");
    } else if (table.kind == Kind::Animation) {
        const auto clip = *column(table, "clip");
        const auto seconds = *column(table, "seconds");
        const auto loop = *column(table, "loop");
        struct Clip {
            std::vector<std::size_t> frames;
            bool loop = false;
            double duration = 0;
        };
        QMap<QString, Clip> clips;
        std::vector<double> starts(table.rows.size());
        for (std::size_t index = 0; index < table.rows.size(); ++index) {
            const auto& row = table.rows[index];
            const auto& clipName = row[qsizetype(clip)];
            const auto duration = row[qsizetype(seconds)].toDouble();
            const bool repeating = row[qsizetype(loop)] == "true";
            auto& group = clips[clipName];
            const auto end = group.duration + duration;
            if (clipName.isEmpty() || !(end > group.duration) || !std::isfinite(end))
                return std::unexpected(QStringLiteral("Row %1 needs a clip name and a positive frame duration.").arg(index + 1));
            if (!group.frames.empty() && group.loop != repeating)
                return std::unexpected(QStringLiteral("Row %1 must use the same loop setting as the other frames of %2.").arg(index + 1).arg(clipName));
            starts[index] = group.duration;
            group.frames.push_back(index);
            group.duration = end;
            group.loop = repeating;
        }
        Body frame, duration, finished;
        QStringList names;
        for (auto it = clips.cbegin(); it != clips.cend(); ++it) {
            const auto& group = it.value();
            names.append(it.key());
            const auto length = real(group.duration);
            const auto matches = "clip == " + quote(it.key());
            Body body{module.block(Local{{"time", Type::F64, "Math.Max(elapsed, 0.0)"}})};
            if (group.loop)
                body.push_back(module.block(SetVariable{"time", "time - Math.Floor(time / " + length + ") * " + length}));
            auto steps = ordered(module, group.frames, 0, group.frames.size(),
                [&](std::size_t index) { return "time < " + real(starts[index]); }, at);
            body.insert(body.end(), std::make_move_iterator(steps.begin()), std::make_move_iterator(steps.end()));
            frame.push_back(module.branch(matches, std::move(body)));
            duration.push_back(module.branch(matches, {module.result(length)}));
            finished.push_back(module.branch(matches,
                {module.result(group.loop ? "false" : "elapsed >= " + length)}));
        }
        frame.push_back(module.result("None()"));
        duration.push_back(module.result("0.0"));
        finished.push_back(module.result("false"));
        const auto annotate = [&] {
            auto& choices = std::get<Routine>(module.document.blocks.back().content).firstArgumentChoices;
            for (const auto& clipName : names)
                choices.push_back(quote(clipName));
        };
        const std::vector<Parameter> playback{{"clip", Type::String}, {"elapsed", Type::F64}};
        module.routine("Frame" + name, optional, playback, std::move(frame));
        annotate();
        module.routine("Duration" + name, Type::F64, {{"clip", Type::String}}, std::move(duration));
        annotate();
        module.routine("Finished" + name, Type::Boolean, playback, std::move(finished));
        annotate();
    } else if (table.kind == Kind::Strings) {
        if (table.columns.size() < 2)
            return std::unexpected(QStringLiteral("Add at least one language column."));
        Body translate{module.block(Local{{"row", optional, "Find" + name + "(key)"}}, {})};
        Body choices;
        const auto defaultColumn = key == 0 ? 1U : 0U;
        const auto fallback = std::ranges::find(table.columns, table.fallbackLocale, &Column::name);
        const bool useFallback = !table.fallbackLocale.isEmpty();
        if (useFallback && (fallback == table.columns.end() || std::size_t(fallback - table.columns.begin()) == key))
            return std::unexpected(QStringLiteral("Choose an existing language column as the fallback."));
        const auto first = useFallback ? std::size_t(fallback - table.columns.begin()) : defaultColumn;
        for (std::size_t field = 0; field < table.columns.size(); ++field) {
            if (field == key)
                continue;
            const auto& name = table.columns[field].name;
            if (table.columns[field].type != "string")
                return std::unexpected(QStringLiteral("Language columns need type string."));
            for (std::size_t row = 0; row < table.rows.size(); ++row) {
                const auto& values = table.rows[row];
                const auto& value = values[qsizetype(field)];
                if (value.isEmpty() ? (!useFallback || field == first) : placeholders(value) != placeholders(values[first]))
                    return std::unexpected(QStringLiteral("Row %1, %2. Fill in a translation with the same placeholders.").arg(row + 1).arg(name));
            }
            const auto value = "row.Value." + name.toStdString();
            choices.push_back(module.branch("locale == " + quote(name) + (useFallback ? " && " + value + " != \"\"" : ""),
                {module.result("Some(" + value + ")")}));
        }
        if (useFallback)
            choices.push_back(module.result("Some(row.Value." + table.fallbackLocale.toStdString() + ")"));
        translate.push_back(module.branch("row.HasValue", std::move(choices)));
        translate.push_back(module.result("None()"));
        module.routine("Translate" + name, std::string("Optional<string>"), {{"key", Type::String}, {"locale", Type::String}}, std::move(translate));
        auto& translationKeys = std::get<Routine>(module.document.blocks.back().content).firstArgumentChoices;
        for (const auto row : order)
            translationKeys.push_back(quote(keyAt(row)));
    } else if (table.kind == Kind::Graph) {
        const auto edge = '@' + table.name;
        if (std::ranges::none_of(table.columns, [&](const Column& field) { return reference(field.type) == table.name; }))
            return std::unexpected(QStringLiteral("Add an edge column of type %1? to reference another node.").arg(edge));
    }
    return {};
}

} // namespace

QStringList translationLocales(const Table& table)
{
    QStringList result;
    if (table.kind == Kind::Strings)
        for (const auto& column : table.columns)
            if (column.name != table.key)
                result.append(column.name);
    return result;
}

QString translatedText(const Table& table, const QString& key, const QString& locale)
{
    const auto column = [&](const QString& name) {
        return qsizetype(std::ranges::find(table.columns, name, &Column::name) - table.columns.begin());
    };
    const auto keyColumn = column(table.key);
    const auto field = locale == table.key ? qsizetype(table.columns.size()) : column(locale);
    for (const auto& row : table.rows) {
        if (row.value(keyColumn) != key)
            continue;
        const auto value = row.value(field);
        return value.isEmpty() && !table.fallbackLocale.isEmpty() ? row.value(column(table.fallbackLocale)) : value;
    }
    return {};
}

QStringList inputChoices(const QString& type)
{
    if (type == "gamepadButton")
        return {"LeftFaceUp", "LeftFaceRight", "LeftFaceDown", "LeftFaceLeft",
            "RightFaceUp", "RightFaceRight", "RightFaceDown", "RightFaceLeft",
            "LeftTrigger1", "LeftTrigger2", "RightTrigger1", "RightTrigger2",
            "MiddleLeft", "Middle", "MiddleRight", "LeftThumb", "RightThumb"};
    if (type == "gamepadAxis")
        return {"LeftX", "LeftY", "RightX", "RightY", "LeftTrigger", "RightTrigger"};
    if (type != "inputKey")
        return {};
    QStringList keys{"Space", "Enter", "Escape", "Tab", "Backspace", "Insert", "Delete", "Home", "End",
        "Left", "Right", "Up", "Down", "PageUp", "PageDown", "Zero", "One", "Two", "Three", "Four",
        "Five", "Six", "Seven", "Eight", "Nine", "Apostrophe", "Comma", "Minus", "Period", "Slash",
        "Semicolon", "Equal", "LeftBracket", "Backslash", "RightBracket", "Grave", "CapsLock",
        "ScrollLock", "NumLock", "PrintScreen", "Pause", "LeftShift", "LeftControl", "LeftAlt",
        "LeftSuper", "RightShift", "RightControl", "RightAlt", "RightSuper"};
    for (char letter = 'A'; letter <= 'Z'; ++letter)
        keys.append(QString(QChar::fromLatin1(letter)));
    for (int index = 1; index <= 12; ++index)
        keys.append(QStringLiteral("F%1").arg(index));
    return keys;
}

QString kindName(Kind kind)
{
    return QString::fromLatin1(kinds.at(std::size_t(kind)));
}

QString layerRoleName(LayerRole role)
{
    switch (role) {
    case LayerRole::Ground: return QStringLiteral("Ground");
    case LayerRole::Decoration: return QStringLiteral("Decoration");
    case LayerRole::Collision: return QStringLiteral("Collision");
    }
    return {};
}

std::vector<TileLayer> effectiveLayers(const Table& table)
{
    return table.layers.empty() ? std::vector<TileLayer>{{QStringLiteral("Ground")}} : table.layers;
}

const Table* roomObjects(const File& file, const Table& map)
{
    const auto objects = std::ranges::find(file.tables, map.projection.objects, &Table::name);
    return objects != file.tables.end() && objects->kind == Kind::RoomObjects ? &*objects : nullptr;
}

std::expected<void, QString> validateRooms(const File& file, const QStringList& scenes)
{
    QSet<QString> linked;
    for (const auto& map : file.tables) {
        if (map.kind != Kind::Tilemap || map.projection.room.isEmpty())
            continue;
        if (!scenes.contains(map.projection.room))
            return std::unexpected(QStringLiteral("%1. Scene %2 does not exist.").arg(map.name, map.projection.room));
        const auto key = map.projection.objects + QChar(0) + map.projection.room;
        if (linked.contains(key))
            return std::unexpected(QStringLiteral("%1. Only one tilemap can place objects from %2 in %3.")
                .arg(map.name, map.projection.objects, map.projection.room));
        linked.insert(key);
    }
    for (const auto& table : file.tables) {
        if (table.kind != Kind::RoomObjects)
            continue;
        const auto roomField = column(table, "room");
        if (!roomField)
            continue;
        for (std::size_t i = 0; i < table.rows.size(); ++i) {
            const auto room = table.rows[i].value(qsizetype(*roomField));
            if (!scenes.contains(room))
                return std::unexpected(QStringLiteral("%1. Row %2. Scene %3 does not exist.").arg(table.name).arg(i + 1).arg(room));
            if (!linked.contains(table.name + QChar(0) + room))
                return std::unexpected(QStringLiteral("%1. Row %2. Link a tilemap to %1 and scene %3.")
                    .arg(table.name).arg(i + 1).arg(room));
        }
    }
    return {};
}

std::expected<File, QString> read(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::unexpected(file.errorString());
    QJsonParseError parse;
    const auto input = QJsonDocument::fromJson(file.readAll(), &parse).object();
    if (parse.error || input["format"] != "flowlang.data" || input["version"] != 1 || !input["id"].isString() ||
        !input["name"].isString() || !input["tables"].isArray())
        return std::unexpected(QStringLiteral("Invalid or unsupported FlowLang data file."));
    File result{input["id"].toString(), input["name"].toString(), {}};
    for (const auto& entry : input["tables"].toArray()) {
        const auto object = entry.toObject();
        const auto kind = object["kind"].toString();
        const auto found = std::ranges::find_if(kinds, [&](auto spelling) { return kind == QString::fromLatin1(spelling); });
        if (found == kinds.end() || !object["columns"].isArray() || !object["rows"].isArray())
            return std::unexpected(QStringLiteral("Invalid table kind, columns, or rows."));
        Table table{object["name"].toString(), object["rowType"].toString(), object["key"].toString(),
            Kind(found - kinds.begin())};
        if (table.kind == Kind::Strings) {
            if (object.contains("fallbackLocale") && !object["fallbackLocale"].isString())
                return std::unexpected(QStringLiteral("Invalid fallback language."));
            table.fallbackLocale = object["fallbackLocale"].toString();
        }
        if (table.kind == Kind::Tilemap && object.contains("projection")) {
            const auto projection = object["projection"].toObject();
            if (!projection["isometric"].isBool() || projection["width"].toInt() < 1 || projection["height"].toInt() < 1)
                return std::unexpected(QStringLiteral("Invalid tilemap projection."));
            table.projection = {projection["isometric"].toBool(), projection["width"].toInt(), projection["height"].toInt(),
                projection["room"].toString(), projection["objects"].toString()};
            if (object.contains("layers") && !object["layers"].isArray())
                return std::unexpected(QStringLiteral("Invalid tilemap layers."));
            for (const auto& layerValue : object["layers"].toArray()) {
                const auto layer = layerValue.toObject();
                const auto role = layer["role"].toString();
                if (role != "Ground" && role != "Decoration" && role != "Collision")
                    return std::unexpected(QStringLiteral("Invalid tilemap layer role."));
                table.layers.push_back({layer["name"].toString(), role == "Ground" ? LayerRole::Ground :
                    role == "Decoration" ? LayerRole::Decoration : LayerRole::Collision});
            }
        }
        for (const auto& field : object["columns"].toArray()) {
            const auto column = field.toObject();
            if (!column["name"].isString() || !column["type"].isString())
                return std::unexpected(QStringLiteral("Invalid table column."));
            table.columns.push_back({column["name"].toString(), column["type"].toString()});
        }
        for (const auto& item : object["rows"].toArray()) {
            QStringList row;
            if (!item.isArray())
                return std::unexpected(QStringLiteral("A table row must be an array."));
            for (const auto& cell : item.toArray()) {
                if (!cell.isString())
                    return std::unexpected(QStringLiteral("Store data cells as text. The column supplies the type."));
                row.append(cell.toString());
            }
            if (std::size_t(row.size()) != table.columns.size())
                return std::unexpected(QStringLiteral("Every row must contain one cell per column."));
            table.rows.push_back(std::move(row));
        }
        result.tables.push_back(std::move(table));
    }
    return result;
}

std::expected<Document, QString> compile(const File& file, const QString& projectFolder)
{
    if (file.id.isEmpty() || !identifier(file.name))
        return std::unexpected(QStringLiteral("Give the data file an ID and a valid module name."));
    QHash<QString, QSet<QString>> keys;
    QSet<QString> declarations;
    for (const auto& table : file.tables) {
        if (!identifier(table.name) || !identifier(table.rowType) || keys.contains(table.name))
            return std::unexpected(QStringLiteral("Use distinct table names and valid row type names."));
        QStringList names{table.rowType, table.name + "Ref", table.name + "Count", table.name + "At",
            "Find" + table.name, "Resolve" + table.name};
        if (table.kind == Kind::Curve) names.append("Sample" + table.name);
        if (table.kind == Kind::Grid || table.kind == Kind::Tilemap) names.append("Cell" + table.name);
        if (table.kind == Kind::Tilemap)
            for (const auto* operation : {"WorldX", "WorldY", "TileX", "TileY", "TileWidth", "TileHeight", "TileOn", "Blocked", "LayerCount", "LayerName", "LayerRole"})
                names.append(operation + table.name);
        if (table.kind == Kind::Tilemap)
            names.append({"Layer" + table.name + "Count", "Layer" + table.name + "At"});
        if (table.kind == Kind::RoomObjects)
            names.append({"Room" + table.name + "Count", "Room" + table.name + "At"});
        if (table.kind == Kind::Animation)
            for (const auto* operation : {"Frame", "Duration", "Finished"})
                names.append(operation + table.name);
        if (table.kind == Kind::Strings) names.append("Translate" + table.name);
        if (table.kind == Kind::Weighted) names.append("Pick" + table.name);
        for (const auto& name : names) {
            if (name.startsWith("_DataRow") || declarations.contains(name))
                return std::unexpected(QStringLiteral("Name %1 is already used by a data declaration.").arg(name));
            declarations.insert(name);
        }
        const auto key = column(table, table.key);
        if (!key || table.columns[*key].type != "string")
            return std::unexpected(QStringLiteral("Table %1 needs a string key column.").arg(table.name));
        auto& values = keys[table.name];
        for (const auto& row : table.rows) {
            if (std::size_t(row.size()) != table.columns.size())
                return std::unexpected(QStringLiteral("Every row of %1 must have one cell for every column.").arg(table.name));
            const auto& value = row[qsizetype(*key)];
            if (value.isEmpty() || values.contains(value))
                return std::unexpected(QStringLiteral("Table %1 has an empty or duplicate key %2.").arg(table.name, value));
            values.insert(value);
        }
    }
    Module module{{file.id.toStdString(), {}, SheetKind::Module, file.name.toStdString()}};
    module.document.generatedData = true;
    for (std::size_t i = 0; i < file.tables.size(); ++i) {
        const auto& table = file.tables[i];
        QSet<QString> fields;
        for (const auto& field : table.columns) {
            if (!identifier(field.name) || fields.contains(field.name) ||
                (declared(field.type) == DeclaredType(Type::Void) && !keys.contains(reference(field.type))) ||
                (field.type.startsWith('@') && !keys.contains(reference(field.type))) ||
                field.type == "char" || field.type == "json")
                return std::unexpected(QStringLiteral("Table %1 has an invalid or duplicate column %2.").arg(table.name, field.name));
            fields.insert(field.name);
        }
        if (auto result = validateVisuals(table, file, projectFolder); !result)
            return std::unexpected(QStringLiteral("%1. %2").arg(table.name, result.error()));
        if (auto result = generate(module, table, i, keys, projectFolder); !result)
            return std::unexpected(QStringLiteral("%1. %2").arg(table.name, result.error()));
    }
    return std::move(module.document);
}

std::expected<void, QString> write(const QString& path, const File& file)
{
    QJsonArray tables;
    for (const auto& table : file.tables) {
        QJsonArray columns;
        QJsonArray rows;
        for (const auto& column : table.columns)
            columns.append(QJsonObject{{"name", column.name}, {"type", column.type}});
        for (const auto& row : table.rows)
            rows.append(QJsonArray::fromStringList(row));
        QJsonObject object{{"name", table.name}, {"rowType", table.rowType}, {"key", table.key},
            {"kind", kindName(table.kind)}, {"columns", columns}, {"rows", rows}};
        if (table.kind == Kind::Strings && !table.fallbackLocale.isEmpty())
            object["fallbackLocale"] = table.fallbackLocale;
        if (table.kind == Kind::Tilemap) {
            QJsonObject projection{{"isometric", table.projection.isometric},
                {"width", table.projection.width}, {"height", table.projection.height}};
            if (!table.projection.room.isEmpty() || !table.projection.objects.isEmpty()) {
                projection["room"] = table.projection.room;
                projection["objects"] = table.projection.objects;
            }
            object["projection"] = projection;
            if (!table.layers.empty()) {
                QJsonArray layers;
                for (const auto& layer : table.layers)
                    layers.append(QJsonObject{{"name", layer.name}, {"role", layerRoleName(layer.role)}});
                object["layers"] = layers;
            }
        }
        tables.append(object);
    }
    return storage::writeBytes(path, QJsonDocument(QJsonObject{{"format", "flowlang.data"}, {"version", 1},
        {"id", file.id}, {"name", file.name}, {"tables", tables}}).toJson());
}

std::expected<void, QString> changeKey(File& file, std::size_t tableIndex, std::size_t rowIndex, const QString& key)
{
    auto& table = file.tables.at(tableIndex);
    const auto keyColumn = *column(table, table.key);
    auto& value = table.rows.at(rowIndex)[qsizetype(keyColumn)];
    if (key == value)
        return {};
    if (key.isEmpty() || std::ranges::any_of(table.rows, [&](const QStringList& row) { return row[qsizetype(keyColumn)] == key; }))
        return std::unexpected(QStringLiteral("Enter a nonempty key unique to this table."));
    const auto old = std::exchange(value, key);
    if (old.isEmpty())
        return {};
    for (auto& source : file.tables)
        for (std::size_t i = 0; i < source.columns.size(); ++i)
            if (reference(source.columns[i].type) == table.name)
                for (auto& row : source.rows)
                    if (row[qsizetype(i)] == old)
                        row[qsizetype(i)] = key;
    return {};
}

} // namespace flow::data
