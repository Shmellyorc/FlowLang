#pragma once

#include <QWidget>

#include <functional>

class QJsonObject;
class QTreeWidget;
class QLabel;
class QLineEdit;

namespace flow::studio {

class FlameGraph;

class ProfilerPanel final : public QWidget {
public:
    using Navigate = std::function<void(const QString&, const QString&)>;
    ProfilerPanel(Navigate navigate, QWidget* parent = nullptr);
    void clear();
    void setProfile(const QJsonObject& profile);

private:
    QTreeWidget* hotspots_;
    FlameGraph* graph_;
    QLabel* summary_;
    QLineEdit* filter_;
};

} // namespace flow::studio
