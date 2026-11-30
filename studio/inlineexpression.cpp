#include "studio/inlineexpression.h"

#include "compiler/expression.h"

#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QCompleter>
#include <QAbstractItemView>
#include <QVariant>
#include <QPushButton>
#include <QScreen>

#include <memory>

namespace flow::studio {
namespace {

struct Tile {
    QString text;
    std::unique_ptr<Tile> left;
    std::unique_ptr<Tile> right;

    bool combined() const { return left != nullptr; }

    QString expression() const
    {
        if (!combined())
            return text;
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
    return parentOf(*root.right, child);
}

QString operationLabel(const QString& operation)
{
    if (operation == "*") return QStringLiteral("×");
    if (operation == "/") return QStringLiteral("÷");
    if (operation == "-") return QStringLiteral("−");
    return operation;
}

std::unique_ptr<Tile> fromSyntax(const Syntax& syntax)
{
    const auto text = QString::fromStdString(syntax.text);
    if (syntax.kind == SyntaxKind::Name || syntax.kind == SyntaxKind::Integer || syntax.kind == SyntaxKind::Decimal)
        return std::make_unique<Tile>(Tile{text});
    if (syntax.kind == SyntaxKind::Prefix && (text == "-" || text == "+")) {
        if (auto value = fromSyntax(syntax.children.front()))
            return std::make_unique<Tile>(Tile{text + value->expression()});
    }
    if (syntax.kind == SyntaxKind::Member) {
        if (auto base = fromSyntax(syntax.children.front()))
            return std::make_unique<Tile>(Tile{base->expression() + '.' + text});
    }
    if (syntax.kind == SyntaxKind::Binary && (text.size() == 1 && QStringLiteral("+-*/%").contains(text))) {
        auto left = fromSyntax(syntax.children[0]);
        auto right = fromSyntax(syntax.children[1]);
        if (left && right)
            return std::make_unique<Tile>(Tile{text, std::move(left), std::move(right)});
    }
    return nullptr;
}

class InlineEditor final : public QFrame {
public:
    InlineEditor(QWidget* parent, Theme theme, QString expression, QStringList choices,
                 std::vector<CallChoices> calls, std::function<void(const QString&)> commit)
        : QFrame(parent, Qt::Popup), original_(std::move(expression)), choices_(std::move(choices)),
          calls_(std::move(calls)), commit_(std::move(commit))
    {
        const auto syntax = parseExpression(original_.toStdString());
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
                if (active_->combined())
                    return;
                auto left = std::make_unique<Tile>(Tile{active_->text.isEmpty() ? QStringLiteral("0") : active_->text});
                auto right = std::make_unique<Tile>(Tile{QStringLiteral("1")});
                auto* next = right.get();
                *active_ = Tile{operation, std::move(left), std::move(right)};
                active_ = next;
                rebuild();
            });
        }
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
        tiles_ = new QHBoxLayout;
        layout->addLayout(tiles_);
        auto* commands = new QHBoxLayout;
        auto* values = new QPushButton(tr("Choose value"), this);
        values->setFocusPolicy(Qt::NoFocus);
        commands->addWidget(values);
        commands->addStretch();
        auto* cancel = new QPushButton(tr("Cancel"), this);
        auto* accept = new QPushButton(tr("Apply"), this);
        accept->setObjectName("applyInlineExpression");
        commands->addWidget(cancel);
        commands->addWidget(accept);
        layout->addLayout(commands);
        connect(values, &QPushButton::clicked, this, [this] {
            if (!editor_)
                return;
            editor_->setFocus();
            editor_->chooseValue();
        });
        connect(cancel, &QPushButton::clicked, this, &QWidget::close);
        connect(accept, &QPushButton::clicked, this, [this] { apply(); });
        rebuild();
    }

    void focusActive()
    {
        if (editor_) {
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
            editor_ = static_cast<ExpressionEdit*>(watched);
            active_ = static_cast<Tile*>(editor_->property("tile").value<void*>());
        }
        return QFrame::eventFilter(watched, event);
    }

private:
    void apply()
    {
        const auto output = changed_ ? root_->expression() : original_;
        close();
        commit_(output);
    }

    QWidget* widgetFor(Tile& tile)
    {
        if (!tile.combined()) {
            auto* field = new ExpressionEdit(this);
            field->setObjectName("inlineOperand");
            field->setProperty("tile", QVariant::fromValue(static_cast<void*>(&tile)));
            field->setText(tile.text);
            field->setChoices(choices_, calls_);
            field->setMinimumWidth(58);
            field->setMaximumWidth(tile.text.size() > 12 ? 340 : 140);
            field->installEventFilter(this);
            if (&tile == active_ || !editor_)
                editor_ = field;
            connect(field, &QLineEdit::textChanged, this, [this, &tile](const QString& text) {
                tile.text = text;
                changed_ = true;
            });
            connect(field, &QLineEdit::returnPressed, this, [this] { apply(); });
            return field;
        }

        auto* frame = new QFrame(this);
        frame->setObjectName("expressionTile");
        auto* layout = new QHBoxLayout(frame);
        layout->setContentsMargins(6, 3, 6, 3);
        layout->setSpacing(6);
        auto* label = new QLabel(operationLabel(tile.text), frame);
        label->setObjectName("expressionOperator");
        layout->addWidget(widgetFor(*tile.left));
        layout->addWidget(label);
        layout->addWidget(widgetFor(*tile.right));
        return frame;
    }

    void rebuild()
    {
        editor_ = nullptr;
        if (auto* item = tiles_->takeAt(0)) {
            item->widget()->hide();
            item->widget()->deleteLater();
            delete item;
            changed_ = true;
        }
        tiles_->addWidget(widgetFor(*root_));
        focusActive();
        adjustSize();
    }

    QString original_;
    QStringList choices_;
    std::vector<CallChoices> calls_;
    std::function<void(const QString&)> commit_;
    std::unique_ptr<Tile> root_;
    Tile* active_ = nullptr;
    ExpressionEdit* editor_ = nullptr;
    QHBoxLayout* tiles_ = nullptr;
    bool changed_ = false;
};

} // namespace

void editInlineExpression(QWidget* parent, QPoint anchor, Theme theme, QString expression,
                          QStringList choices, std::vector<CallChoices> calls,
                          std::function<void(const QString&)> commit)
{
    auto* editor = new InlineEditor(parent, theme, std::move(expression), std::move(choices), std::move(calls), std::move(commit));
    if (const auto* screen = QGuiApplication::screenAt(anchor)) {
        const auto bounds = screen->availableGeometry();
        anchor.setX(qBound(bounds.left(), anchor.x(), qMax(bounds.left(), bounds.right() + 1 - editor->width())));
        anchor.setY(qBound(bounds.top(), anchor.y(), qMax(bounds.top(), bounds.bottom() + 1 - editor->height())));
    }
    editor->move(anchor);
    editor->show();
    editor->focusActive();
}

} // namespace flow::studio
