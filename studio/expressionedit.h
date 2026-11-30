#pragma once

#include "studio/catalog.h"

#include <QLineEdit>

class QCompleter;
class QStringListModel;

namespace flow::studio {

struct CallChoices {
    QString target;
    std::vector<QStringList> arguments;
};

class ExpressionEdit final : public QLineEdit {
public:
    explicit ExpressionEdit(QWidget* parent = nullptr);
    void setChoices(QStringList symbols, std::vector<CallChoices> calls);
    void chooseValue();

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void suggest(bool force, bool allChoices = false);
    void insertChoice(const QString& choice);

    QCompleter* popup_;
    QStringListModel* model_;
    QStringList symbols_;
    std::vector<CallChoices> calls_;
};

} // namespace flow::studio
