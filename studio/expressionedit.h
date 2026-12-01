#pragma once

#include "studio/catalog.h"
#include "studio/theme.h"

#include <QLineEdit>
#include <QPlainTextEdit>

class QCompleter;
class QStringListModel;

namespace flow::studio {

struct CallChoices {
    QString target;
    std::vector<QStringList> arguments;
    QString signature;
    QString result;
    QStringList parameterNames;
};

template<class Editor>
class ExpressionField : public Editor {
public:
    explicit ExpressionField(QWidget* parent = nullptr);
    QString text() const;
    void setText(const QString& text);
    void setChoices(QStringList symbols, std::vector<CallChoices> calls, QString expected = {});
    void chooseValue();
    void setEditorPreferences(EditorPreferences preferences);
    const QStringList& symbols() const { return symbols_; }
    const std::vector<CallChoices>& calls() const { return calls_; }

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    int cursorPosition() const;
    void suggest(bool force, bool allChoices = false);
    void updateHint();
    void insertChoice(const QString& choice);

    QCompleter* popup_;
    QStringListModel* model_;
    QStringList symbols_;
    QString expected_;
    bool signatureHints_ = true;
    std::vector<CallChoices> calls_;
};

class ExpressionEdit final : public ExpressionField<QLineEdit> {
public:
    using ExpressionField::ExpressionField;
};

class WrappedExpressionEdit final : public ExpressionField<QPlainTextEdit> {
    Q_OBJECT

public:
    explicit WrappedExpressionEdit(QWidget* parent = nullptr);

signals:
    void returnPressed();

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void insertFromMimeData(const QMimeData* source) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void fitHeight();
};

} // namespace flow::studio
