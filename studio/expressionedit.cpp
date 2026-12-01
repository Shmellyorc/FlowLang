#include "studio/expressionedit.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QMimeData>
#include <QTextLayout>
#include <QTextDocument>
#include <type_traits>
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
    int start = 0;
    QString label;
};

std::optional<std::vector<ArgumentPosition>> callStack(const QString& text, int cursor)
{
    struct Context {
        QChar quote;
        bool interpolatedText = false;
        std::size_t callsBefore = 0;
    };
    std::vector<Context> contexts(1);
    std::vector<ArgumentPosition> stack;
    for (int position = 0; position < cursor; ++position) {
        const auto character = text[position];
        const auto next = position + 1 < cursor ? text[position + 1] : QChar{};
        const auto context = contexts.back();
        if (!context.quote.isNull()) {
            if (character == '\\') {
                ++position;
            } else if (character == context.quote) {
                contexts.pop_back();
            } else if (context.interpolatedText && (character == '{' || character == '}')) {
                if (character == next)
                    ++position;
                else if (character == '{')
                    contexts.push_back({{}, false, stack.size()});
            }
            continue;
        }
        if (character == '$' && next == '"') {
            contexts.push_back({next, true});
            ++position;
        } else if (character == '"' || character == '\'') {
            contexts.push_back({character});
        } else if (character == '}' && contexts.size() > 1) {
            stack.resize(context.callsBefore);
            contexts.pop_back();
        } else if (character == '<' && position > 0 && nameCharacter(text[position - 1])) {
            int depth = 1;
            int end = position + 1;
            for (; end < text.size() && depth > 0; ++end) {
                const auto part = text[end];
                if (part == '<')
                    ++depth;
                else if (part == '>')
                    --depth;
                else if (!nameCharacter(part) && part != ',' && !part.isSpace())
                    break;
            }
            while (end < text.size() && text[end].isSpace())
                ++end;
            if (depth == 0 && end < text.size() && text[end] == '(') {
                if (end >= cursor)
                    break;
                const auto start = wordStart(text, position);
                stack.push_back({text.mid(start, position - start), 0, end + 1});
                position = end;
            }
        } else if (character == '(') {
            int end = position;
            while (end > 0 && text[end - 1].isSpace())
                --end;
            const auto start = wordStart(text, end);
            stack.push_back({text.mid(start, end - start), 0, position + 1});
        } else if (character == '[') {
            stack.push_back({});
        } else if ((character == ')' || character == ']') && stack.size() > context.callsBefore) {
            stack.pop_back();
        } else if (character == ',' && stack.size() > context.callsBefore) {
            ++stack.back().index;
            stack.back().start = position + 1;
            stack.back().label.clear();
        } else if (character == ':' && stack.size() > context.callsBefore &&
                   next != ':' && (position == 0 || text[position - 1] != ':')) {
            auto& argument = stack.back();
            const auto label = text.mid(argument.start, position - argument.start).trimmed();
            if (!argument.target.isEmpty() && !label.isEmpty() &&
                std::ranges::all_of(label, [](QChar c) { return c.isLetterOrNumber() || c == '_'; }))
                argument.label = label;
        }
    }
    const auto context = contexts.back();
    if (!context.quote.isNull())
        return std::nullopt;
    stack.erase(stack.begin(), stack.begin() + context.callsBefore);
    return stack;
}

QString singleLine(QString input)
{
    return input.replace(QStringLiteral("\r\n"), QStringLiteral(" ")).replace(u'\n', u' ').replace(u'\r', u' ')
        .replace(QChar::LineSeparator, u' ').replace(QChar::ParagraphSeparator, u' ');
}

} // namespace

template<class Editor>
ExpressionField<Editor>::ExpressionField(QWidget* parent)
    : Editor(parent), popup_(new QCompleter(this)), model_(new QStringListModel(this))
{
    popup_->setModel(model_);
    popup_->setWidget(this);
    popup_->setCompletionMode(QCompleter::PopupCompletion);
    popup_->setCaseSensitivity(Qt::CaseInsensitive);
    if constexpr (std::is_same_v<Editor, QLineEdit>)
        QObject::connect(this, &QLineEdit::textEdited, this, [this] { suggest(false); });
    else
        QObject::connect(this, &QPlainTextEdit::textChanged, this, [this] { suggest(false); });
    QObject::connect(this, &Editor::textChanged, this, &ExpressionField::updateHint);
    QObject::connect(this, &Editor::cursorPositionChanged, this, &ExpressionField::updateHint);
    QObject::connect(popup_, qOverload<const QString&>(&QCompleter::activated), this, &ExpressionField::insertChoice);
}

template<class Editor>
QString ExpressionField<Editor>::text() const
{
    if constexpr (std::is_same_v<Editor, QLineEdit>)
        return Editor::text();
    else
        return singleLine(this->toPlainText());
}

template<class Editor>
void ExpressionField<Editor>::setText(const QString& input)
{
    if constexpr (std::is_same_v<Editor, QLineEdit>)
        Editor::setText(input);
    else
        this->setPlainText(singleLine(input));
}

template<class Editor>
int ExpressionField<Editor>::cursorPosition() const
{
    if constexpr (std::is_same_v<Editor, QLineEdit>)
        return Editor::cursorPosition();
    else
        return this->textCursor().position();
}

template<class Editor>
void ExpressionField<Editor>::setChoices(QStringList symbols, std::vector<CallChoices> calls, QString expected)
{
    symbols_ = std::move(symbols);
    calls_ = std::move(calls);
    expected_ = std::move(expected);
    popup_->popup()->hide();
    updateHint();
}

template<class Editor>
void ExpressionField<Editor>::setEditorPreferences(EditorPreferences preferences)
{
    auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(preferences.textSize);
    this->setFont(font);
    signatureHints_ = preferences.signatureHints;
    updateHint();
}

template<class Editor>
void ExpressionField<Editor>::updateHint()
{
    const auto context = callStack(text(), cursorPosition());
    if (signatureHints_ && context) {
        for (auto it = context->rbegin(); it != context->rend(); ++it) {
            const auto call = std::ranges::find(calls_, it->target, &CallChoices::target);
            if (call != calls_.end() && !call->signature.isEmpty()) {
                this->setToolTip(QStringLiteral("%1  ·  %2").arg(call->signature,
                    it->label.isEmpty() ? this->tr("Argument %1").arg(it->index + 1) : it->label));
                return;
            }
        }
    }
    this->setToolTip(expected_.isEmpty() ? QString{} : this->tr("Expected type  %1").arg(expected_));
}

template<class Editor>
void ExpressionField<Editor>::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space && event->modifiers() == Qt::ControlModifier) {
        suggest(true);
        event->accept();
    } else {
        Editor::keyPressEvent(event);
    }
}

template<class Editor>
void ExpressionField<Editor>::chooseValue()
{
    this->selectAll();
    suggest(true, true);
}

template<class Editor>
void ExpressionField<Editor>::suggest(bool force, bool allChoices)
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
            const auto index = it->label.isEmpty() ? it->index : static_cast<std::size_t>(call->parameterNames.indexOf(it->label));
            if (index < call->arguments.size())
                choices = call->arguments[index];
            matched = true;
            break;
        }
    }
    if (!matched)
        for (const auto& call : calls_)
            if (call.result != "void" && (expected_.isEmpty() || call.result.isEmpty() || call.result == expected_))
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
    QRect area = this->cursorRect();
    if constexpr (std::is_same_v<Editor, QPlainTextEdit>)
        area.translate(this->viewport()->pos());
    area.setWidth(qMax(180, popup_->popup()->sizeHintForColumn(0) + 24));
    popup_->complete(area);
}

template<class Editor>
void ExpressionField<Editor>::insertChoice(const QString& choice)
{
    const auto cursor = cursorPosition();
    const auto start = wordStart(text(), cursor);
    int end = cursor;
    while (end < text().size() && nameCharacter(text()[end]))
        ++end;
    if constexpr (std::is_same_v<Editor, QLineEdit>) {
        if (!this->hasSelectedText())
            this->setSelection(start, end - start);
        this->insert(choice);
    } else {
        auto selection = this->textCursor();
        if (!selection.hasSelection()) {
            selection.setPosition(start);
            selection.setPosition(end, QTextCursor::KeepAnchor);
        }
        selection.insertText(choice);
        this->setTextCursor(selection);
    }
    if (choice.endsWith('('))
        suggest(true);
}

template class ExpressionField<QLineEdit>;
template class ExpressionField<QPlainTextEdit>;

WrappedExpressionEdit::WrappedExpressionEdit(QWidget* parent) : ExpressionField(parent)
{
    setLineWrapMode(QPlainTextEdit::WidgetWidth);
    setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setTabChangesFocus(true);
    document()->setDocumentMargin(3);
    connect(this, &QPlainTextEdit::textChanged, this, &WrappedExpressionEdit::fitHeight);
    fitHeight();
}

void WrappedExpressionEdit::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Enter || event->key() == Qt::Key_Return) {
        event->accept();
        if (!(event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))
            emit returnPressed();
        return;
    }
    ExpressionField::keyPressEvent(event);
}

void WrappedExpressionEdit::insertFromMimeData(const QMimeData* source)
{
    if (source->hasText())
        insertPlainText(singleLine(source->text()));
}

void WrappedExpressionEdit::resizeEvent(QResizeEvent* event)
{
    ExpressionField::resizeEvent(event);
    fitHeight();
}

void WrappedExpressionEdit::changeEvent(QEvent* event)
{
    ExpressionField::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        fitHeight();
}

void WrappedExpressionEdit::fitHeight()
{
    QTextLayout layout(text(), font());
    layout.setTextOption(document()->defaultTextOption());
    const auto available = qMax(20.0, viewport()->width() - 2 * document()->documentMargin());
    constexpr int maxLines = 5;
    int lines = 0;
    layout.beginLayout();
    while (lines < maxLines) {
        auto line = layout.createLine();
        if (!line.isValid())
            break;
        line.setLineWidth(available);
        ++lines;
    }
    layout.endLayout();
    const auto height = qMax(lines, 1) * fontMetrics().lineSpacing() + 12;
    if (minimumHeight() != height)
        setFixedHeight(height);
}

} // namespace flow::studio
