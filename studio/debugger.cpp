#include "studio/debugger.h"

#include "compiler/expression.h"

#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <bit>
#include <limits>
#include <variant>

namespace flow::studio {
namespace {

struct WatchValue {
    QString kind;
    QString text;
    bool truncated = false;
};

using Evaluation = std::expected<WatchValue, QString>;

WatchValue fromVariable(const QJsonObject& value)
{
    return {value["kind"].toString(), value["value"].toString(), value["truncated"].toBool()};
}

QString displayed(const WatchValue& value)
{
    if (value.kind == "string") {
        auto literal = QJsonDocument(QJsonArray{value.text}).toJson(QJsonDocument::Compact);
        return QString::fromUtf8(literal.sliced(1, literal.size() - 2)) + (value.truncated ? "…" : "");
    }
    if (value.kind == "collection")
        return QObject::tr("%1 items").arg(value.text);
    return value.text + (value.truncated ? "…" : "");
}

std::optional<QString> pathOf(const Syntax& syntax)
{
    if (syntax.kind == SyntaxKind::Name)
        return QString::fromStdString(syntax.text);
    if (syntax.kind == SyntaxKind::Member)
        if (const auto parent = pathOf(syntax.children.front()))
            return *parent + '.' + QString::fromStdString(syntax.text);
    return std::nullopt;
}

Evaluation boolean(bool value)
{
    return WatchValue{"boolean", value ? QStringLiteral("true") : QStringLiteral("false")};
}

bool numeric(const WatchValue& value)
{
    return value.kind == "integer" || value.kind == "float" || value.kind == "unsigned";
}

template<class T>
std::optional<bool> compare(QStringView op, T first, T second)
{
    if (op == u"==") return first == second;
    if (op == u"!=") return first != second;
    if (op == u"<") return first < second;
    if (op == u"<=") return first <= second;
    if (op == u">") return first > second;
    if (op == u">=") return first >= second;
    return std::nullopt;
}

Evaluation jsonValue(const WatchValue& source, const QString& member, std::optional<qsizetype> index)
{
    if (source.kind != "json")
        return std::unexpected(QObject::tr("This value has no such preview field."));
    if (source.truncated || source.text == "<invalid>")
        return std::unexpected(QObject::tr("A complete JSON value is required."));
    const auto parsed = QJsonDocument::fromJson(QByteArray("[") + source.text.toUtf8() + ']');
    if (parsed.array().isEmpty())
        return std::unexpected(QObject::tr("A complete JSON value is required."));
    const auto parent = parsed.array().first();
    QJsonValue value = QJsonValue::Undefined;
    if (index) {
        const auto array = parent.toArray();
        if (*index >= 0 && *index < array.size())
            value = array.at(*index);
    } else {
        value = parent.toObject().value(member);
    }
    if (value.isUndefined())
        return std::unexpected(QObject::tr("The JSON value has no such member."));
    if (value.isString())
        return WatchValue{"string", value.toString()};
    if (value.isBool())
        return boolean(value.toBool());
    if (value.isDouble()) {
        const auto number = value.toDouble();
        const auto integer = value.toInteger();
        if (number == static_cast<double>(integer))
            return WatchValue{"integer", QString::number(integer)};
        return WatchValue{"float", QString::number(number, 'g', 17)};
    }
    if (value.isNull())
        return WatchValue{"json", "null"};
    const auto nested = value.isObject() ? QJsonDocument(value.toObject()) : QJsonDocument(value.toArray());
    return WatchValue{"json", QString::fromUtf8(nested.toJson(QJsonDocument::Compact))};
}

Evaluation evaluate(const Syntax& syntax, const QHash<QString, WatchValue>& values)
{
    const auto token = QString::fromStdString(syntax.text);
    if (const auto path = pathOf(syntax)) {
        if (const auto found = values.constFind(*path); found != values.cend())
            return *found;
        if (syntax.kind == SyntaxKind::Name)
            return std::unexpected(QObject::tr("%1 is out of scope").arg(*path));
    }
    if (syntax.kind == SyntaxKind::Member || syntax.kind == SyntaxKind::Index) {
        const auto parent = evaluate(syntax.children.front(), values);
        if (!parent)
            return parent;
        if (syntax.kind == SyntaxKind::Member)
            return jsonValue(*parent, token, {});
        const auto index = evaluate(syntax.children[1], values);
        if (!index)
            return index;
        if (index->kind == "string")
            return jsonValue(*parent, index->text, {});
        bool valid = false;
        const auto offset = index->text.toLongLong(&valid);
        if (!valid || index->kind != "integer" || offset > std::numeric_limits<qsizetype>::max() ||
            offset < std::numeric_limits<qsizetype>::min())
            return std::unexpected(QObject::tr("Use an integer index or string key."));
        return jsonValue(*parent, {}, static_cast<qsizetype>(offset));
    }

    if (syntax.kind == SyntaxKind::Integer || syntax.kind == SyntaxKind::Decimal ||
        syntax.kind == SyntaxKind::String || syntax.kind == SyntaxKind::Boolean || syntax.kind == SyntaxKind::Character) {
        const auto literal = readLiteral(syntax, {});
        if (!literal)
            return std::unexpected(QString::fromStdString(literal.error()));
        if (literal->type == Type::String)
            return WatchValue{"string", QString::fromStdString(std::get<std::string>(literal->value))};
        if (literal->type == Type::Boolean)
            return boolean(std::get<bool>(literal->value));
        if (literal->type == Type::Character) {
            const auto character = static_cast<char32_t>(std::get<std::uint64_t>(literal->value));
            return WatchValue{"character", QString::fromUcs4(&character, 1)};
        }
        if (literal->type == Type::F64)
            return WatchValue{"float", QString::number(std::get<double>(literal->value), 'g', 17)};
        return WatchValue{"integer", QString::number(std::get<std::uint64_t>(literal->value))};
    }

    if (syntax.kind != SyntaxKind::Prefix && syntax.kind != SyntaxKind::Binary)
        return std::unexpected(QObject::tr("Watches support read-only values and operators."));
    if (syntax.kind == SyntaxKind::Prefix && syntax.numericLiteral()) {
        const auto literal = readLiteral(syntax, {});
        if (!literal)
            return std::unexpected(QString::fromStdString(literal.error()));
        if (literal->type == Type::F64)
            return WatchValue{"float", QString::number(std::get<double>(literal->value), 'g', 17)};
        return WatchValue{"integer", QString::number(std::bit_cast<std::int64_t>(std::get<std::uint64_t>(literal->value)))};
    }

    auto left = evaluate(syntax.children.front(), values);
    if (!left)
        return left;
    if (syntax.kind == SyntaxKind::Prefix) {
        if (token == "!" && left->kind == "boolean")
            return boolean(left->text != "true");
        if (numeric(*left) && token == "+")
            return left;
        if (token == "-" && left->kind == "float")
            return WatchValue{"float", QString::number(-left->text.toDouble(), 'g', 17)};
        if (token == "-" && (left->kind == "integer" || left->kind == "unsigned")) {
            const auto bits = left->kind == "unsigned" ? left->text.toULongLong() :
                static_cast<quint64>(left->text.toLongLong());
            const quint64 result = quint64{0} - bits;
            return WatchValue{left->kind, left->kind == "unsigned" ? QString::number(result) :
                QString::number(std::bit_cast<qint64>(result))};
        }
        return std::unexpected(QObject::tr("The operator does not accept this type."));
    }

    if ((token == "&&" || token == "||") && left->kind == "boolean") {
        const bool first = left->text == "true";
        if ((token == "&&" && !first) || (token == "||" && first))
            return boolean(first);
    }
    auto right = evaluate(syntax.children[1], values);
    if (!right)
        return right;
    if (left->truncated || right->truncated)
        return std::unexpected(QObject::tr("This operation requires the complete value."));
    if (left->kind == "boolean" && right->kind == "boolean") {
        if (token == "&&" || token == "||")
            return right;
    }

    if (numeric(*left) && numeric(*right)) {
        if (left->kind == "float" || right->kind == "float") {
            const auto a = left->text.toDouble(), b = right->text.toDouble();
            if (auto result = compare(token, a, b)) return boolean(*result);
            double result = 0;
            if (token == "+") result = a + b;
            else if (token == "-") result = a - b;
            else if (token == "*") result = a * b;
            else if (token == "/") result = a / b;
            else return std::unexpected(QObject::tr("Use an integer for remainder."));
            return WatchValue{"float", QString::number(result, 'g', 17)};
        }

        const bool unsignedResult = left->kind == "unsigned" || right->kind == "unsigned";
        if (unsignedResult && (left->text.startsWith('-') || right->text.startsWith('-')))
            return std::unexpected(QObject::tr("Cannot mix a negative value with an unsigned integer."));
        const auto a = unsignedResult ? left->text.toULongLong() : static_cast<quint64>(left->text.toLongLong());
        const auto b = unsignedResult ? right->text.toULongLong() : static_cast<quint64>(right->text.toLongLong());
        const auto sa = std::bit_cast<qint64>(a), sb = std::bit_cast<qint64>(b);
        const auto comparison = unsignedResult ? compare(token, a, b) : compare(token, sa, sb);
        if (comparison)
            return boolean(*comparison);
        quint64 result = 0;
        if (token == "+") result = a + b;
        else if (token == "-") result = a - b;
        else if (token == "*") result = a * b;
        else if (token == "/" || token == "%") {
            if (b == 0 || (!unsignedResult && sa == std::numeric_limits<qint64>::min() && sb == -1))
                return std::unexpected(QObject::tr("Invalid integer division"));
            result = unsignedResult ? (token == "/" ? a / b : a % b) :
                static_cast<quint64>(token == "/" ? sa / sb : sa % sb);
        } else {
            return std::unexpected(QObject::tr("Unsupported numeric operator"));
        }
        return unsignedResult ? WatchValue{"unsigned", QString::number(result)} :
            WatchValue{"integer", QString::number(std::bit_cast<qint64>(result))};
    }
    if (left->kind == right->kind && (left->kind == "string" || left->kind == "enum" ||
                                      left->kind == "boolean" || left->kind == "character"))
        if (const auto result = compare(token, left->text, right->text))
            return boolean(*result);
    return std::unexpected(QObject::tr("The operator does not accept these types."));
}

void styleTree(QTreeWidget& tree, const QString& name, const QStringList& headings)
{
    tree.setObjectName(name);
    tree.setHeaderLabels(headings);
    tree.setAlternatingRowColors(true);
    tree.header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree.header()->setStretchLastSection(true);
    tree.setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree.setUniformRowHeights(true);
}

} // namespace

DebuggerPanel::DebuggerPanel(QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    state_ = new QLabel(tr("Start Debug to inspect the program."), this);
    state_->setObjectName("debugState");
    controls_ = new QHBoxLayout;
    controls_->addWidget(state_);
    controls_->addStretch();
    layout->addLayout(controls_);

    auto* views = new QSplitter(Qt::Horizontal, this);
    layout->addWidget(views);
    const auto area = [&](const QString& label) {
        auto* widget = new QWidget(views);
        auto* column = new QVBoxLayout(widget);
        column->setContentsMargins(2, 0, 2, 0);
        auto* heading = new QLabel(label, widget);
        auto font = heading->font();
        font.setBold(true);
        heading->setFont(font);
        column->addWidget(heading);
        return column;
    };
    auto* frames = area(tr("Call Stack"));
    stack_ = new QTreeWidget(views);
    styleTree(*stack_, "debugCallStack", {tr("Frame"), tr("Source")});
    stack_->setRootIsDecorated(false);
    frames->addWidget(stack_);
    auto* variables = area(tr("Locals and Globals"));
    locals_ = new QTreeWidget(views);
    styleTree(*locals_, "debugLocals", {tr("Name"), tr("Value"), tr("Type")});
    variables->addWidget(locals_);
    watchPanel_ = new QWidget(this);
    auto* watches = new QVBoxLayout(watchPanel_);
    watches->setContentsMargins(7, 5, 7, 5);
    watchTree_ = new QTreeWidget(watchPanel_);
    styleTree(*watchTree_, "debugWatches", {tr("Expression"), tr("Value"), tr("Type")});
    watchTree_->setRootIsDecorated(false);
    watchTree_->header()->setStretchLastSection(false);
    watchTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    watchTree_->header()->resizeSection(1, 136);
    watchTree_->header()->resizeSection(2, 83);
    watches->addWidget(watchTree_);
    auto* edits = new QHBoxLayout;
    watchInput_ = new QLineEdit(watchPanel_);
    watchInput_->setObjectName("debugWatchInput");
    watchInput_->setPlaceholderText(tr("Expression"));
    auto* add = new QPushButton(tr("Add"), watchPanel_);
    add->setObjectName("addDebugWatch");
    auto* remove = new QPushButton(tr("Remove"), watchPanel_);
    edits->addWidget(watchInput_, 1);
    edits->addWidget(add);
    edits->addWidget(remove);
    watches->addLayout(edits);
    views->setSizes({230, 490});

    connect(stack_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        selectFrame(item ? stack_->indexOfTopLevelItem(item) : -1);
    });
    const auto addWatch = [this] {
        const auto expression = watchInput_->text().trimmed();
        if (expression.isEmpty())
            return;
        if (const auto duplicate = watches_.indexOf(expression); duplicate >= 0 && duplicate != editingWatch_)
            return;
        if (editingWatch_ >= 0 && editingWatch_ < watches_.size())
            watches_[editingWatch_] = expression;
        else
            watches_.push_back(expression);
        editingWatch_ = -1;
        watchInput_->setPlaceholderText(tr("Expression"));
        watchInput_->clear();
        updateWatches();
        emit watchesChanged();
    };
    connect(watchInput_, &QLineEdit::returnPressed, this, addWatch);
    connect(add, &QPushButton::clicked, this, addWatch);
    connect(remove, &QPushButton::clicked, this, [this] {
        const auto row = watchTree_->indexOfTopLevelItem(watchTree_->currentItem());
        if (row >= 0) {
            watches_.removeAt(row);
            if (row == editingWatch_)
                editingWatch_ = -1;
            else if (row < editingWatch_)
                --editingWatch_;
            updateWatches();
            emit watchesChanged();
        }
    });
    connect(watchTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        editingWatch_ = watchTree_->indexOfTopLevelItem(item);
        watchInput_->setPlaceholderText(tr("Edit watch expression"));
        watchInput_->setText(item->text(0));
        watchInput_->setFocus();
        watchInput_->selectAll();
    });
}

void DebuggerPanel::setControls(const QList<QAction*>& actions)
{
    for (auto* action : actions) {
        auto* button = new QToolButton(this);
        button->setDefaultAction(action);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        controls_->addWidget(button);
    }
}

void DebuggerPanel::setWatches(QStringList watches)
{
    watches_ = std::move(watches);
    editingWatch_ = -1;
    watchInput_->clear();
    updateWatches();
}

void DebuggerPanel::setFrames(const QJsonArray& frames, const QHash<QString, QString>& filenames)
{
    frames_ = frames;
    {
        const QSignalBlocker blocker(stack_);
        stack_->clear();
        for (const auto& frame : frames_) {
            const auto data = frame.toObject();
            new QTreeWidgetItem(stack_, {data["name"].toString(), filenames.value(data["document"].toString())});
        }
    }
    state_->setText(tr("Paused before the highlighted block"));
    if (stack_->topLevelItemCount())
        stack_->setCurrentItem(stack_->topLevelItem(0));
}

void DebuggerPanel::clearFrames(const QString& status)
{
    frames_ = {};
    stack_->clear();
    selectFrame(-1);
    state_->setText(status);
}

void DebuggerPanel::selectFrame(int row)
{
    locals_->clear();
    variables_ = {};
    if (row >= 0 && row < frames_.size()) {
        const auto frame = frames_[row].toObject();
        variables_ = frame["variables"].toArray();
        QTreeWidgetItem* globals = nullptr;
        QTreeWidgetItem* locals = nullptr;
        QHash<QString, QTreeWidgetItem*> bindings;
        for (const auto& item : variables_) {
            const auto variable = item.toObject();
            auto*& group = variable["global"].toBool() ? globals : locals;
            if (!group) {
                group = new QTreeWidgetItem(locals_, {variable["global"].toBool() ? tr("Globals") : tr("Locals")});
                group->setExpanded(true);
            }
            const auto name = variable["name"].toString();
            const auto separator = name.lastIndexOf('.');
            auto* parent = separator >= 0 ? bindings.value(name.left(separator), group) : group;
            const auto value = displayed(fromVariable(variable));
            auto* binding = new QTreeWidgetItem(parent, {name.mid(separator + 1), value, variable["type"].toString()});
            binding->setToolTip(1, value);
            bindings.insert(name, binding);
        }
        emit frameSelected(frame["document"].toString(), frame["block"].toString());
    }
    updateWatches();
}

void DebuggerPanel::updateWatches()
{
    const auto selected = watchTree_->indexOfTopLevelItem(watchTree_->currentItem());
    watchTree_->clear();
    QHash<QString, WatchValue> bindings;
    for (const auto& item : variables_) {
        const auto variable = item.toObject();
        const auto name = variable["name"].toString();
        const auto value = fromVariable(variable);
        bindings.insert(name, value);
        if (value.kind == "collection")
            bindings.insert(name + ".Count", {"integer", value.text});
    }
    for (const auto& expression : watches_) {
        QString value;
        QString type;
        if (stack_->currentItem()) {
            const auto syntax = parseExpression(expression.toStdString());
            if (!syntax) {
                value = QString::fromStdString(syntax.error());
            } else if (const auto result = evaluate(*syntax, bindings)) {
                value = displayed(*result);
                type = result->kind;
            } else {
                value = result.error();
            }
        }
        auto* row = new QTreeWidgetItem(watchTree_, {expression, value, type});
        row->setToolTip(1, value);
    }
    if (selected >= 0)
        watchTree_->setCurrentItem(watchTree_->topLevelItem(selected));
}

} // namespace flow::studio
