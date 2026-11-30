#include "studio/expressionedit.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QKeyEvent>
#include <QStringListModel>

#include <algorithm>

namespace flow::studio {
namespace {

bool nameCharacter(QChar character)
{
    return character.isLetterOrNumber() || character == '_' || character == '.';
}

int wordStart(const QString& text, int cursor)
{
    while (cursor > 0 && nameCharacter(text[cursor - 1]))
        --cursor;
    return cursor;
}

struct ArgumentPosition {
    QString target;
    std::size_t index = 0;
};

std::optional<std::vector<ArgumentPosition>> callStack(const QString& text, int cursor)
{
    std::vector<ArgumentPosition> stack;
    QChar quote;
    bool escaped = false;
    for (int position = 0; position < cursor; ++position) {
        const auto character = text[position];
        if (!quote.isNull()) {
            if (!escaped && character == quote)
                quote = {};
            if (escaped)
                escaped = false;
            else
                escaped = character == '\\';
        } else if (character == '"' || character == '\'') {
            quote = character;
        } else if (character == '(') {
            int end = position;
            while (end > 0 && text[end - 1].isSpace())
                --end;
            const auto start = wordStart(text, end);
            stack.push_back({text.mid(start, end - start)});
        } else if (character == ')' && !stack.empty()) {
            stack.pop_back();
        } else if (character == ',' && !stack.empty()) {
            ++stack.back().index;
        }
    }
    if (!quote.isNull())
        return std::nullopt;
    return stack;
}

} // namespace

ExpressionEdit::ExpressionEdit(QWidget* parent)
    : QLineEdit(parent), popup_(new QCompleter(this)), model_(new QStringListModel(this))
{
    popup_->setModel(model_);
    popup_->setWidget(this);
    popup_->setCompletionMode(QCompleter::PopupCompletion);
    popup_->setCaseSensitivity(Qt::CaseInsensitive);
    connect(this, &QLineEdit::textEdited, this, [this] { suggest(false); });
    connect(popup_, qOverload<const QString&>(&QCompleter::activated), this, &ExpressionEdit::insertChoice);
}

void ExpressionEdit::setChoices(QStringList symbols, std::vector<CallChoices> calls)
{
    symbols_ = std::move(symbols);
    calls_ = std::move(calls);
    popup_->popup()->hide();
}

void ExpressionEdit::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space && event->modifiers() == Qt::ControlModifier) {
        suggest(true);
        event->accept();
    } else {
        QLineEdit::keyPressEvent(event);
    }
}

void ExpressionEdit::chooseValue()
{
    selectAll();
    suggest(true, true);
}

void ExpressionEdit::suggest(bool force, bool allChoices)
{
    const auto input = text();
    const auto cursor = cursorPosition();
    const auto contexts = callStack(input, allChoices ? 0 : cursor);
    if (!contexts) {
        popup_->popup()->hide();
        return;
    }

    const auto start = wordStart(input, cursor);
    const auto prefix = allChoices ? QString{} : input.mid(start, cursor - start);
    QStringList choices = symbols_;
    bool matched = false;
    for (auto it = contexts->rbegin(); it != contexts->rend(); ++it) {
        const auto call = std::ranges::find(calls_, it->target, &CallChoices::target);
        if (call != calls_.end()) {
            if (it->index < call->arguments.size())
                choices = call->arguments[it->index];
            matched = true;
            break;
        }
    }
    if (!matched)
        for (const auto& call : calls_)
            choices.push_back(call.target + '(');
    choices.removeDuplicates();
    if (!force && (prefix.isEmpty() || choices.contains(prefix))) {
        popup_->popup()->hide();
        return;
    }
    model_->setStringList(choices);
    popup_->setCompletionPrefix(prefix);
    if (popup_->completionCount() == 0) {
        popup_->popup()->hide();
        return;
    }
    QRect area = cursorRect();
    area.setWidth(qMax(180, popup_->popup()->sizeHintForColumn(0) + 24));
    popup_->complete(area);
}

void ExpressionEdit::insertChoice(const QString& choice)
{
    const auto cursor = cursorPosition();
    const auto start = wordStart(text(), cursor);
    int end = cursor;
    while (end < text().size() && nameCharacter(text()[end]))
        ++end;
    if (!hasSelectedText())
        setSelection(start, end - start);
    insert(choice);
    if (choice.endsWith('('))
        suggest(true);
}

} // namespace flow::studio
