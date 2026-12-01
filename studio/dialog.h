#pragma once

#include <QDialog>
#include <QList>

class QPushButton;

namespace flow::studio {

class StudioDialog : public QDialog {
public:
    explicit StudioDialog(QWidget* parent = nullptr, Qt::WindowFlags flags = {});

    int exec() override;

private:
    void prepareChrome();
    bool chromeReady_ = false;
};

// Use for dialogs that assemble their own action row.
void styleDialogActions(const QList<QPushButton*>& buttons, QPushButton* primary = nullptr);

} // namespace flow::studio
