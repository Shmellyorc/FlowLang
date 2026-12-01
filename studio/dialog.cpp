#include "studio/dialog.h"
#include "studio/icons.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>

namespace flow::studio {
namespace {

constexpr int actionHeight = 36;
constexpr int actionWidth = 94;
constexpr int titleHeight = 44;

class DialogTitlebar final : public QWidget {
public:
    using QWidget::QWidget;

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton || window()->isMaximized())
            return;
        if (auto* handle = window()->windowHandle(); handle && handle->startSystemMove())
            return;
        offset_ = event->globalPosition().toPoint() - window()->frameGeometry().topLeft();
        dragging_ = true;
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (dragging_ && event->buttons().testFlag(Qt::LeftButton))
            window()->move(event->globalPosition().toPoint() - offset_);
    }

    void mouseReleaseEvent(QMouseEvent*) override { dragging_ = false; }

private:
    QPoint offset_;
    bool dragging_ = false;
};

bool belongsTo(const QWidget* widget, const QDialog* owner)
{
    for (auto* parent = widget->parentWidget(); parent; parent = parent->parentWidget())
        if (const auto* dialog = qobject_cast<const QDialog*>(parent))
            return dialog == owner;
    return false;
}

void styleButtonBox(QDialogButtonBox& box)
{
    box.setProperty("studioActionBox", true);
    box.setAttribute(Qt::WA_StyledBackground);
    box.setContentsMargins(0, 8, 0, 0);
    QList<QPushButton*> actions;
    QPushButton* primary = nullptr;
    for (auto* button : box.buttons()) {
        auto* push = qobject_cast<QPushButton*>(button);
        if (!push)
            continue;
        push->setFixedHeight(actionHeight);
        switch (box.buttonRole(button)) {
        case QDialogButtonBox::AcceptRole:
        case QDialogButtonBox::YesRole:
            if (!primary || push->isDefault())
                primary = push;
            [[fallthrough]];
        case QDialogButtonBox::RejectRole:
        case QDialogButtonBox::NoRole:
            actions.append(push);
            break;
        default:
            break;
        }
    }
    styleDialogActions(actions, primary);
}

} // namespace

void styleDialogActions(const QList<QPushButton*>& buttons, QPushButton* primary)
{
    if (primary) {
        primary->setStyleSheet(QStringLiteral(R"(
            QPushButton { background-color: #6939d6; color: white; border: 1px solid #825be8;
                border-radius: 5px; padding: 4px 13px; font-weight: 600; }
            QPushButton:hover { background-color: #7545e3; }
            QPushButton:pressed { background-color: #5428b9; }
            QPushButton:disabled { background-color: #594588; color: #e2dbf3; border-color: #77649d; }
        )"));
    }
    int width = actionWidth;
    for (const auto* button : buttons)
        width = qMax(width, button->sizeHint().width());
    for (auto* button : buttons)
        button->setFixedSize(width, actionHeight);
}

StudioDialog::StudioDialog(QWidget* parent, Qt::WindowFlags flags)
    : QDialog(parent, flags | Qt::Dialog | Qt::FramelessWindowHint)
{
    setProperty("studioDialog", true);
}

int StudioDialog::exec()
{
    prepareChrome();
    return QDialog::exec();
}

void StudioDialog::prepareChrome()
{
    if (chromeReady_ || !layout())
        return;
    chromeReady_ = true;
    const auto sizeBefore = size();
    const bool explicitlySized = testAttribute(Qt::WA_Resized);
    const auto bounds = screen()->availableGeometry().size();
    auto* body = new QWidget(this);
    body->setLayout(layout());

    auto* shell = new QVBoxLayout(this);
    shell->setContentsMargins(1, 1, 1, 1);
    shell->setSpacing(0);
    auto* header = new DialogTitlebar(this);
    header->setObjectName("studioDialogTitlebar");
    header->setAttribute(Qt::WA_StyledBackground);
    header->setFixedHeight(titleHeight);
    auto* titleRow = new QHBoxLayout(header);
    titleRow->setContentsMargins(16, 5, 8, 5);
    titleRow->setSpacing(5);
    auto* title = new QLabel(windowTitle(), header);
    title->setObjectName("studioDialogTitle");
    title->setTextFormat(Qt::PlainText);
    connect(this, &QWidget::windowTitleChanged, title, &QLabel::setText);
    titleRow->addWidget(title, 1);
    const auto captionButton = [&](Icon glyph, const QString& text, const char* name) {
        auto* button = new QToolButton(header);
        button->setObjectName(name);
        button->setIcon(icon(glyph));
        button->setIconSize({16, 16});
        button->setAccessibleName(text);
        button->setToolTip(text);
        button->setFixedSize(28, 28);
        button->setFocusPolicy(Qt::NoFocus);
        titleRow->addWidget(button);
        return button;
    };
    if (windowFlags().testFlag(Qt::WindowMaximizeButtonHint)) {
        auto* maximize = captionButton(Icon::Maximize, tr("Maximize or restore"), "maximizeStudioDialog");
        connect(maximize, &QToolButton::clicked, this, [this] {
            if (isMaximized())
                showNormal();
            else
                showMaximized();
        });
    }
    auto* close = captionButton(Icon::Close, tr("Close"), "closeStudioDialog");
    connect(close, &QToolButton::clicked, this, &QDialog::reject);
    shell->addWidget(header);
    shell->addWidget(body, 1);
    for (auto* button : body->findChildren<QPushButton*>())
        if (belongsTo(button, this))
            button->setFixedHeight(actionHeight);
    for (auto* box : body->findChildren<QDialogButtonBox*>())
        if (belongsTo(box, this))
            styleButtonBox(*box);
    setSizeGripEnabled(true);
    if (explicitlySized)
        resize(QSize(sizeBefore.width(), sizeBefore.height() + titleHeight).boundedTo(bounds));
}

} // namespace flow::studio
