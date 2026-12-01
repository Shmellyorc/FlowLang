#pragma once

#include <QHash>
#include <QJsonArray>
#include <QStringList>
#include <QWidget>

class QAction;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QTreeWidget;

namespace flow::studio {

class DebuggerPanel final : public QWidget {
    Q_OBJECT

public:
    explicit DebuggerPanel(QWidget* parent = nullptr);

    void setControls(const QList<QAction*>& actions);
    QStringList watches() const { return watches_; }
    void setWatches(QStringList watches);
    void setFrames(const QJsonArray& frames, const QHash<QString, QString>& filenames, bool navigate);
    void clearFrames(const QString& status);
    QWidget* watchPanel() const { return watchPanel_; }

signals:
    void frameSelected(const QString& document, const QString& block);
    void watchesChanged();

private:
    void selectFrame(int row, bool navigate = true);
    void updateWatches();

    QHBoxLayout* controls_;
    QLabel* state_;
    QTreeWidget* stack_;
    QTreeWidget* locals_;
    QTreeWidget* watchTree_;
    QWidget* watchPanel_;
    QLineEdit* watchInput_;
    QJsonArray frames_;
    QJsonArray variables_;
    QStringList watches_;
    int editingWatch_ = -1;
};

} // namespace flow::studio
