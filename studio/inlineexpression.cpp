#include "studio/inlineexpression.h"

#include "compiler/expression.h"

#include <QFrame>
#include <QGuiApplication>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QClipboard>
#include <QScrollArea>
#include <QResizeEvent>
#include <QTextLayout>
#include <QToolButton>
#include <QKeyEvent>
#include <QCompleter>
#include <QAbstractItemView>
#include <QVariant>
#include <QPushButton>
#include <QScreen>

#include <memory>

namespace flow::studio {
namespace {

constexpr ExpressionOperator operators[] {
    {"+", "Add", "1"},
    {"-", "Subtract", "0"},
    {"*", "Multiply", "1"},
    {"/", "Divide", "1"},
    {"%", "Remainder", "1"},
    {"==", "Equals", "0"},
    {"!=", "Does Not Equal", "0"},
    {"<", "Less Than", "0"},
    {"<=", "At Most", "0"},
    {">", "Greater Than", "0"},
    {">=", "At Least", "0"},
    {"&&", "And", "false"},
    {"||", "Or", "false"},
    {"!", "Not", "false"},
};

struct Tile {
    QString text;
    std::unique_ptr<Tile> left;
    std::unique_ptr<Tile> right;

    bool combined() const { return left != nullptr; }

    QString expression() const
    {
        if (!combined())
            return text;
        if (!right)
            return QStringLiteral("!(%1)").arg(left->expression());
        return QStringLiteral("(%1 %2 %3)").arg(left->expression(), text, right->expression());
    }
};

Tile* parentOf(Tile& root, const Tile* child)
{
    if (!root.combined())
        return nullptr;
    if (root.left.get() == child || root.right.get() == child)
        return &root;
    if (auto* parent = parentOf(*root.left, child))
        return parent;
    return root.right ? parentOf(*root.right, child) : nullptr;
}

QString operationLabel(const QString& operation)
{
    if (operation == "*") return QStringLiteral("×");
    if (operation == "/") return QStringLiteral("÷");
    if (operation == "-") return QStringLiteral("−");
    return operation;
}

QString typeArgumentSuffix(const Syntax& syntax)
{
    if (syntax.typeArguments.empty())
        return {};
    QStringList arguments;
    for (const auto argument : syntax.typeArguments)
        arguments.push_back(QString::fromUtf8(argument));
    return '<' + arguments.join(", ") + '>';
}

std::unique_ptr<Tile> fromSyntax(const Syntax& syntax)
{
    const auto text = QString::fromStdString(syntax.text) + typeArgumentSuffix(syntax);
    if (syntax.kind == SyntaxKind::Name || syntax.kind == SyntaxKind::Integer ||
        syntax.kind == SyntaxKind::Decimal || syntax.kind == SyntaxKind::Boolean)
        return std::make_unique<Tile>(Tile{text});
    if (syntax.kind == SyntaxKind::String || syntax.kind == SyntaxKind::Character || syntax.kind == SyntaxKind::Interpolation)
        return std::make_unique<Tile>(Tile{QString::fromUtf8(syntax.token)});
    if (syntax.kind == SyntaxKind::Prefix) {
        if (auto value = fromSyntax(syntax.children.front())) {
            if (text == "!")
                return std::make_unique<Tile>(Tile{text, std::move(value)});
            return std::make_unique<Tile>(Tile{text + value->expression()});
        }
    }
    if (syntax.kind == SyntaxKind::Member) {
        if (auto base = fromSyntax(syntax.children.front()))
            return std::make_unique<Tile>(Tile{base->expression() + '.' + text});
    }
    if (syntax.kind == SyntaxKind::Binary) {
        auto left = fromSyntax(syntax.children[0]);
        auto right = fromSyntax(syntax.children[1]);
        if (left && right)
            return std::make_unique<Tile>(Tile{text, std::move(left), std::move(right)});
    }
    if (syntax.kind == SyntaxKind::Call || syntax.kind == SyntaxKind::Index) {
        const auto callee = fromSyntax(syntax.children.front());
        QStringList arguments;
        for (std::size_t i = 1; i < syntax.children.size(); ++i) {
            const auto operand = fromSyntax(syntax.children[i]);
            if (!operand)
                return nullptr;
            arguments.push_back(operand->expression());
        }
        if (callee && syntax.kind == SyntaxKind::Call)
            return std::make_unique<Tile>(Tile{callee->expression() + '(' + arguments.join(", ") + ')'});
        if (callee && arguments.size() == 1)
            return std::make_unique<Tile>(Tile{callee->expression() + '[' + arguments.front() + ']'});
    }
    return nullptr;
}

class PreviewWidget final : public QWidget {
public:
    PreviewWidget(Theme theme, EditorPreferences preferences, QScrollArea& scroll)
        : QWidget(&scroll), theme_(theme), preferences_(preferences), scroll_(scroll)
    {
        setObjectName("inlineExpressionPreview");
        auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setPixelSize(preferences.textSize);
        setFont(font);
    }

    void setExpression(const QString& value)
    {
        expression_ = value;
        setToolTip(value.toHtmlEscaped().prepend("<pre>").append("</pre>"));
        updateHeight();
        update();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        updateHeight();
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        layoutExpressionPreview(&painter, QPoint(1, 1), width() - 2, font(), expression_, theme_,
            preferences_.expressionDisplay);
    }

private:
    void updateHeight()
    {
        const auto size = layoutExpressionPreview(nullptr, {}, width() - 2, font(), expression_, theme_,
            preferences_.expressionDisplay);
        const int height = size.height() + 2;
        if (minimumHeight() != height)
            setFixedHeight(height);
        const int visible = qMin(height, 175);
        if (scroll_.minimumHeight() != visible)
            scroll_.setFixedHeight(visible);
    }

    Theme theme_;
    EditorPreferences preferences_;
    QScrollArea& scroll_;
    QString expression_;
};

class InlineEditor final : public QFrame {
public:
    InlineEditor(QWidget* parent, Theme theme, QString expression, QStringList choices,
                 std::vector<CallChoices> calls, std::function<void(const QString&)> commit, EditorPreferences preferences)
        : QFrame(parent, Qt::Popup), original_(std::move(expression)), choices_(std::move(choices)),
          calls_(std::move(calls)), commit_(std::move(commit)), preferences_(preferences)
    {
        const auto source = original_.toStdString();
        const auto syntax = parseExpression(source);
        if (syntax)
            root_ = fromSyntax(*syntax);
        if (!root_)
            root_ = std::make_unique<Tile>(Tile{original_});
        active_ = root_.get();
        setObjectName("inlineExpressionEditor");
        setAttribute(Qt::WA_DeleteOnClose);
        setFrameShape(QFrame::StyledPanel);
        const auto& palette = colors(theme);
        setStyleSheet(QStringLiteral(
            "QFrame#inlineExpressionEditor {background:%1; border:1px solid %2; border-radius:6px;}"
            "QFrame#expressionTile {background:%3; border:1px solid %2; border-radius:12px;}"
            "QLabel#expressionOperator {color:%4; font-weight:bold;}").arg(
            palette.surface.name(), palette.conditionBorder.name(), palette.condition.name(), palette.text.name()));

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(10, 10, 10, 10);
        layout->setSpacing(8);
        auto* tools = new QHBoxLayout;
        for (const QString operation : {QString("+"), QString("-"), QString("*"), QString("/"), QString("%")}) {
            auto* button = new QPushButton(operationLabel(operation), this);
            button->setObjectName(QStringLiteral("expressionOperator_") + operation);
            button->setToolTip(tr("Combine the focused value with another value"));
            button->setFocusPolicy(Qt::NoFocus);
            tools->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, operation] {
                insertOperator(operation);
            });
        }
        auto* other = new QToolButton(this);
        other->setText(tr("Compare and Logic"));
        other->setPopupMode(QToolButton::InstantPopup);
        other->setFocusPolicy(Qt::NoFocus);
        auto* menu = new QMenu(other);
        for (const auto& operation : operators) {
            const auto token = QString::fromLatin1(operation.token);
            if (!QStringLiteral("+-*/%").contains(token))
                menu->addAction(tr(operation.label), this, [this, token] { insertOperator(token); });
        }
        other->setMenu(menu);
        tools->addWidget(other);
        auto* remove = new QPushButton(tr("Remove operator"), this);
        remove->setFocusPolicy(Qt::NoFocus);
        remove->setToolTip(tr("Keep the focused value and remove its enclosing operator"));
        tools->addWidget(remove);
        connect(remove, &QPushButton::clicked, this, [this] {
            auto* parent = parentOf(*root_, active_);
            if (!parent)
                return;
            const auto value = active_->text;
            active_ = parent;
            *parent = Tile{value};
            rebuild();
        });
        tools->addStretch();
        layout->addLayout(tools);
        auto* operands = new QScrollArea(this);
        operands->setFrameShape(QFrame::NoFrame);
        operands->setWidgetResizable(true);
        operands->setMaximumHeight(170);
        tilesScroll_ = operands;
        layout->addWidget(operands);
        auto* previewScroll = new QScrollArea(this);
        previewScroll->setFrameShape(QFrame::NoFrame);
        previewScroll->setWidgetResizable(true);
        previewScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        preview_ = new PreviewWidget(theme, preferences, *previewScroll);
        previewScroll->setWidget(preview_);
        layout->addWidget(previewScroll);
        parseStatus_ = new QLabel(this);
        parseStatus_->setWordWrap(true);
        parseStatus_->setTextFormat(Qt::PlainText);
        layout->addWidget(parseStatus_);
        auto* commands = new QHBoxLayout;
        auto* values = new QPushButton(tr("Choose value"), this);
        values->setFocusPolicy(Qt::NoFocus);
        commands->addWidget(values);
        auto* copy = new QPushButton(tr("Copy Expression"), this);
        copy->setObjectName("copyInlineExpression");
        commands->addWidget(copy);
        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(currentExpression()); });
        commands->addStretch();
        auto* cancel = new QPushButton(tr("Cancel"), this);
        apply_ = new QPushButton(tr("Apply"), this);
        apply_->setObjectName("applyInlineExpression");
        commands->addWidget(cancel);
        commands->addWidget(apply_);
        layout->addLayout(commands);
        connect(values, &QPushButton::clicked, this, [this] {
            if (!editor_)
                return;
            editor_->setFocus();
            editor_->chooseValue();
        });
        connect(cancel, &QPushButton::clicked, this, &QWidget::close);
        connect(apply_, &QPushButton::clicked, this, [this] { apply(); });
        rebuild();
    }

    void focusActive()
    {
        if (editor_) {
            tilesScroll_->ensureWidgetVisible(editor_);
            editor_->setFocus();
            editor_->selectAll();
        }
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            if (const auto* popup = watched->findChild<QCompleter*>(); popup && popup->popup()->isVisible())
                return false;
            close();
            return true;
        }
        if (event->type() == QEvent::FocusIn) {
            editor_ = static_cast<WrappedExpressionEdit*>(watched);
            active_ = static_cast<Tile*>(editor_->property("tile").value<void*>());
            tilesScroll_->ensureWidgetVisible(editor_);
        }
        return QFrame::eventFilter(watched, event);
    }

private:
    void insertOperator(const QString& operation)
    {
        if (active_->combined())
            return;
        const auto seed = expressionWithOperator(operation, active_->text);
        const auto source = seed.toStdString();
        const auto parsed = parseExpression(source);
        if (parsed) {
            if (auto replacement = fromSyntax(*parsed)) {
                auto* next = replacement->right ? replacement->right.get() : replacement->left.get();
                *active_ = std::move(*replacement);
                active_ = next;
                rebuild();
            }
        }
    }

    QString currentExpression() const
    {
        return changed_ ? root_->expression() : original_;
    }

    void updatePreview()
    {
        const auto value = currentExpression();
        preview_->setExpression(value);
        QString message;
        if (root_->combined() || value.startsWith(QStringLiteral("$\""))) {
            const auto input = value.toStdString();
            if (const auto syntax = parseExpression(input); !syntax)
                message = QString::fromStdString(syntax.error());
        }
        parseStatus_->setText(message);
        parseStatus_->setVisible(!message.isEmpty());
        apply_->setEnabled(message.isEmpty());
    }

    void apply()
    {
        if (!apply_->isEnabled())
            return;
        const auto output = currentExpression();
        close();
        commit_(output);
    }

    QWidget* widgetFor(Tile& tile)
    {
        if (!tile.combined()) {
            auto* field = new WrappedExpressionEdit(this);
            field->setObjectName("inlineOperand");
            field->setProperty("tile", QVariant::fromValue(static_cast<void*>(&tile)));
            field->setText(tile.text);
            field->setChoices(choices_, calls_);
            field->setEditorPreferences(preferences_);
            field->setMinimumWidth(58);
            if (&tile != root_.get())
                field->setMaximumWidth(tile.text.size() > 12 ? 340 : 140);
            field->installEventFilter(this);
            if (&tile == active_ || !editor_)
                editor_ = field;
            connect(field, &QPlainTextEdit::textChanged, this, [this, &tile, field] {
                tile.text = field->text();
                changed_ = true;
                updatePreview();
            });
            connect(field, &WrappedExpressionEdit::returnPressed, this, [this] { apply(); });
            return field;
        }

        auto* frame = new QFrame(this);
        frame->setObjectName("expressionTile");
        auto* layout = new QHBoxLayout(frame);
        layout->setContentsMargins(6, 3, 6, 3);
        layout->setSpacing(6);
        auto* label = new QLabel(operationLabel(tile.text), frame);
        label->setObjectName("expressionOperator");
        if (tile.right) {
            layout->addWidget(widgetFor(*tile.left));
            layout->addWidget(label);
            layout->addWidget(widgetFor(*tile.right));
        } else {
            layout->addWidget(label);
            layout->addWidget(widgetFor(*tile.left));
        }
        return frame;
    }

    void rebuild()
    {
        editor_ = nullptr;
        if (auto* previous = tilesScroll_->takeWidget()) {
            previous->hide();
            previous->deleteLater();
            changed_ = true;
        }
        auto* tile = widgetFor(*root_);
        tilesScroll_->setWidget(tile);
        tilesScroll_->setMinimumHeight(qMin(170, qMax(60, tile->minimumSizeHint().height() + 12)));
        updatePreview();
        focusActive();

    }

    QString original_;
    QStringList choices_;
    std::vector<CallChoices> calls_;
    std::function<void(const QString&)> commit_;
    std::unique_ptr<Tile> root_;
    Tile* active_ = nullptr;
    WrappedExpressionEdit* editor_ = nullptr;
    EditorPreferences preferences_;
    QScrollArea* tilesScroll_ = nullptr;
    PreviewWidget* preview_ = nullptr;
    QLabel* parseStatus_ = nullptr;
    QPushButton* apply_ = nullptr;
    bool changed_ = false;
};

} // namespace

std::span<const ExpressionOperator> expressionOperators()
{
    return operators;
}

QString expressionWithOperator(QStringView token, const QString& current)
{
    if (token.startsWith(u"TryConvert.")) {
        const auto target = builtinType(token.sliced(11).toString().toStdString());
        if (target && isNumeric(*target))
            return QStringLiteral("%1(%2)").arg(token.toString(), current.trimmed().isEmpty() ? QStringLiteral("0") : current);
    }
    if (token == u"interpolation")
        return current.trimmed().isEmpty() ? QStringLiteral("$\"\"") : QStringLiteral("$\"{%1}\"").arg(current);
    for (const auto& candidate : operators) {
        if (token != QLatin1StringView(candidate.token))
            continue;
        const auto initial = QString::fromLatin1(candidate.initial);
        const auto left = current.trimmed().isEmpty() ? initial : current;
        if (token == u"!")
            return QStringLiteral("!(%1)").arg(left);
        return QStringLiteral("(%1) %2 %3").arg(left, token.toString(), initial);
    }
    return {};
}

QSize layoutExpressionPreview(QPainter* painter, QPoint origin, int width, const QFont& font,
                              const QString& expression, Theme theme, ExpressionDisplay display,
                              ArgumentHints hints, const ExpressionArgumentHints* arguments)
{
    const QFontMetrics metrics(font);
    const int height = qMax(22, metrics.height() + 6);
    if (width < 12)
        return {0, height};
    const auto& palette = colors(theme);
    const auto source = expression.toStdString();
    const auto parsed = parseExpression(source);
    struct Part {
        QString text;
        QColor ink;
        std::vector<Part> children;
        int width = 0;
        bool box = false;
    };
    const auto label = [&](const QString& value, QColor ink) {
        return Part{value, ink, {}, metrics.horizontalAdvance(value) + 6};
    };
    const auto make = [&](const auto& self, const Syntax& syntax, int depth) -> Part {
        if (depth >= 48) {
            const auto slice = syntax.extent.empty() ? syntax.token : syntax.extent;
            return label(QString::fromUtf8(slice).trimmed(), palette.text);
        }
        Part part;
        part.box = true;
        if (syntax.kind == SyntaxKind::Binary) {
            part.children = {self(self, syntax.children[0], depth + 1),
                label(operationLabel(QString::fromStdString(syntax.text)), palette.codeBoolean),
                self(self, syntax.children[1], depth + 1)};
        } else if (syntax.kind == SyntaxKind::Prefix) {
            part.children = {label(operationLabel(QString::fromStdString(syntax.text)), palette.codeBoolean),
                self(self, syntax.children.front(), depth + 1)};
        } else if (syntax.kind == SyntaxKind::Call || syntax.kind == SyntaxKind::Index) {
            const bool call = syntax.kind == SyntaxKind::Call;
            const auto& callee = syntax.children.front();
            const auto name = syntaxName(callee);
            part.children.push_back(label(QString::fromStdString(name) + typeArgumentSuffix(callee) + (call ? '(' : '['),
                palette.conditionSelected));
            if (name.empty())
                part.children.insert(part.children.begin(), self(self, callee, depth + 1));
            const std::vector<std::string>* names = nullptr;
            if (call && arguments && (hints == ArgumentHints::All ||
                (hints == ArgumentHints::Multiple && syntax.children.size() > 2))) {
                if (const auto found = arguments->find(syntax.token); found != arguments->end())
                    names = &found->second;
            }
            for (std::size_t i = 1; i < syntax.children.size(); ++i) {
                if (i != 1)
                    part.children.push_back(label(QStringLiteral(","), palette.muted));
                auto name = syntax.children[i].argumentName;
                if (name.empty() && names && i <= names->size())
                    name = (*names)[i - 1];
                if (!name.empty())
                    part.children.push_back(label(QString::fromUtf8(name) + ": ", palette.muted));
                part.children.push_back(self(self, syntax.children[i], depth + 1));
            }
            part.children.push_back(label(call ? QStringLiteral(")") : QStringLiteral("]"), palette.muted));
        } else if (syntax.kind == SyntaxKind::Interpolation) {
            part.children.push_back(label(QStringLiteral("$\""), palette.codeString));
            for (const auto& child : syntax.children) {
                if (child.extent.empty() && child.kind == SyntaxKind::String) {
                    const auto value = QString::fromStdString(child.text).replace('\n', QStringLiteral("\\n"));
                    part.children.push_back(label(value, palette.codeString));
                } else {
                    part.children.push_back(label(QStringLiteral("{"), palette.codeBoolean));
                    part.children.push_back(self(self, child, depth + 1));
                    part.children.push_back(label(QStringLiteral("}"), palette.codeBoolean));
                }
            }
            part.children.push_back(label(QStringLiteral("\""), palette.codeString));
        } else if (syntax.kind == SyntaxKind::Member && syntaxName(syntax).empty()) {
            part.children = {self(self, syntax.children.front(), depth + 1),
                label('.' + QString::fromStdString(syntax.text), palette.text)};
        } else {
            const auto slice = syntax.extent.empty() ? syntax.token : syntax.extent;
            const auto token = slice.empty() ? QString::fromStdString(syntax.text) : QString::fromUtf8(slice).trimmed();
            const bool string = syntax.kind == SyntaxKind::String || syntax.kind == SyntaxKind::Character;
            return label(token, string ? palette.codeString : syntax.kind == SyntaxKind::Boolean || syntax.numericLiteral() ?
                palette.codeBoolean : palette.text);
        }
        part.width = 10;
        for (const auto& child : part.children)
            part.width += child.width;
        return part;
    };

    auto root = parsed ? make(make, *parsed, 0) : label(expression.isEmpty() ? QObject::tr("<empty>") : expression, palette.muted);
    if (!root.box) {
        const int width = qMax(33, root.width + 10);
        root = Part{{}, {}, {std::move(root)}, width, true};
    }
    if (root.width > width && (display == ExpressionDisplay::Compact || !parsed)) {
        const auto sourceText = expression.isEmpty() ? QObject::tr("<empty>") :
            QString(expression).replace('\n', QStringLiteral("\\n")).replace('\r', QStringLiteral("\\r"));
        const bool compact = display == ExpressionDisplay::Compact;
        QTextLayout lines(compact ? metrics.elidedText(sourceText, Qt::ElideRight, width - 12) : sourceText, font);
        QTextOption options;
        options.setWrapMode(compact ? QTextOption::NoWrap : QTextOption::WrapAtWordBoundaryOrAnywhere);
        lines.setTextOption(options);
        qreal y = 3;
        lines.beginLayout();
        for (auto line = lines.createLine(); line.isValid(); line = lines.createLine()) {
            const int indent = y == 3 ? 0 : qMin(12, width / 5);
            line.setLineWidth(qMax(1, width - 12 - indent));
            line.setPosition(QPointF(6 + indent, y));
            y += line.height();
        }
        lines.endLayout();
        const QSize size(width, qMax(height, qCeil(y) + 3));
        if (painter) {
            painter->save();
            painter->setClipRect(QRect(origin, size), Qt::IntersectClip);
            painter->setPen(palette.conditionBorder);
            painter->setBrush(palette.condition);
            painter->drawRoundedRect(QRect(origin, size).adjusted(0, 0, -1, -1), 6, 6);
            painter->setPen(palette.text);
            lines.draw(painter, origin);
            painter->restore();
        }
        return size;
    }
    const auto paintBox = [&](const QRect& bounds, int depth) {
        painter->setPen(depth % 2 == 0 ? palette.conditionBorder : palette.declarationBorder);
        painter->setBrush(depth % 2 == 0 ? palette.condition : palette.declaration);
        painter->drawRoundedRect(bounds.adjusted(0, 0, -1, -1), 6, 6);
    };
    const auto draw = [&](const auto& self, const Part& part, const QRect& bounds, int depth) -> void {
        if (!part.box) {
            painter->setPen(part.ink);
            painter->drawText(bounds.adjusted(3, 0, -3, 0), Qt::AlignVCenter | Qt::TextSingleLine, part.text);
            return;
        }
        paintBox(bounds, depth);
        int x = bounds.left() + 5;
        const int inset = depth < 3 ? 1 : 0;
        for (const auto& child : part.children) {
            self(self, child, QRect(x, bounds.top() + inset, child.width, bounds.height() - inset * 2), depth + 1);
            x += child.width;
        }
    };
    if (root.width <= width) {
        const QSize size(root.width, height);
        if (painter) {
            painter->save();
            painter->setFont(font);
            painter->setClipRect(QRect(origin, size), Qt::IntersectClip);
            draw(draw, root, QRect(origin, size), 0);
            painter->restore();
        }
        return size;
    }

    struct WrappedPart {
        const Part* part;
        QRect bounds;
        bool inlineFit;
        std::vector<WrappedPart> children;
        QStringList lines;
    };

    const auto wrapPart = [&](const auto& self, const Part& part, int available) -> WrappedPart {
        if (part.width <= available)
            return {&part, QRect(0, 0, part.width, height), true};

        WrappedPart wrapped{&part, QRect(0, 0, available, height), false};
        if (!part.box) {
            const auto content = part.text;
            QTextLayout layout(content, font);
            QTextOption options;
            options.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            layout.setTextOption(options);
            layout.beginLayout();
            for (auto line = layout.createLine(); line.isValid(); line = layout.createLine()) {
                line.setLineWidth(qMax(1, available - 6));
                wrapped.lines.push_back(content.mid(line.textStart(), line.textLength()));
            }
            layout.endLayout();
            wrapped.bounds.setHeight(qMax(height, int(wrapped.lines.size()) * metrics.height() + 6));
            return wrapped;
        }

        const int padding = qBound(0, (available - 16) / 2, 5);
        const int continuation = qBound(0, (available - 55) / 5, 10);
        const int right = available - padding;
        int x = padding;
        int y = 2;
        int rowHeight = 0;
        for (const auto& child : part.children) {
            if (rowHeight && child.width > right - x) {
                x = padding + continuation;
                y += rowHeight + 2;
                rowHeight = 0;
            }
            auto placed = self(self, child, right - x);
            placed.bounds.moveTopLeft({x, y});
            x += placed.bounds.width();
            rowHeight = qMax(rowHeight, placed.bounds.height());
            wrapped.children.push_back(std::move(placed));
        }
        wrapped.bounds.setHeight(y + rowHeight + 2);
        return wrapped;
    };

    const auto wrapped = wrapPart(wrapPart, root, width);
    const auto size = wrapped.bounds.size();
    if (!painter)
        return size;

    painter->save();
    painter->setFont(font);
    painter->setClipRect(QRect(origin, size), Qt::IntersectClip);
    const auto drawWrapped = [&](const auto& self, const WrappedPart& part, QPoint topLeft, int depth) -> void {
        const auto bounds = part.bounds.translated(topLeft);
        if (part.inlineFit) {
            draw(draw, *part.part, bounds, depth);
        } else if (part.part->box) {
            paintBox(bounds, depth);
            for (const auto& child : part.children)
                self(self, child, bounds.topLeft(), depth + 1);
        } else {
            painter->save();
            painter->setClipRect(bounds, Qt::IntersectClip);
            painter->setPen(part.part->ink);
            int y = bounds.top() + 3 + metrics.ascent();
            for (const auto& line : part.lines) {
                painter->drawText(QPoint(bounds.left() + 3, y), line);
                y += metrics.height();
            }
            painter->restore();
        }
    };
    drawWrapped(drawWrapped, wrapped, origin, 0);
    painter->restore();
    return size;
}

void editInlineExpression(QWidget* parent, QPoint anchor, Theme theme, QString expression,
                          QStringList choices, std::vector<CallChoices> calls,
                          std::function<void(const QString&)> commit, EditorPreferences preferences)
{
    auto* editor = new InlineEditor(parent, theme, std::move(expression), std::move(choices), std::move(calls),
        std::move(commit), preferences);
    editor->resize(590, editor->sizeHint().height());
    editor->layout()->activate();
    if (const auto* screen = QGuiApplication::screenAt(anchor)) {
        const auto bounds = screen->availableGeometry();
        editor->setMaximumSize(bounds.size());
        editor->resize(editor->size().boundedTo(bounds.size()));
        anchor.setX(qBound(bounds.left(), anchor.x(), qMax(bounds.left(), bounds.right() + 1 - editor->width())));
        anchor.setY(qBound(bounds.top(), anchor.y(), qMax(bounds.top(), bounds.bottom() + 1 - editor->height())));
    }
    editor->move(anchor);
    editor->show();
    editor->focusActive();
}

} // namespace flow::studio
