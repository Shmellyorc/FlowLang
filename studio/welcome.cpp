#include "studio/window.h"

#include <QCoreApplication>
#include <QDir>
#include <QDockWidget>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QStackedWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include <array>

namespace flow::studio {
namespace {

constexpr auto recentKey = "welcome/recentProjects";
constexpr int recentLimit = 10;

struct Example {
    const char* title;
    const char* path;
    const char* description;
};

constexpr std::array examples{
    Example{QT_TR_NOOP("Hello World"), "hello-world/Hello World.project", QT_TR_NOOP("A small project for your first run.")},
    Example{QT_TR_NOOP("Inventory Audit"), "inventory-audit/Inventory Audit.project", QT_TR_NOOP("JSON, typed errors, and project tests.")},
    Example{QT_TR_NOOP("Raylib Workshop"), "raylib-workshop/Raylib Workshop.project", QT_TR_NOOP("Scenes, tilemaps, and skinnable menus. Uses the Raylib adapter.")}
};

QString examplePath(const QString& relative)
{
    const QDir executable(QCoreApplication::applicationDirPath());
    const QStringList roots{executable.filePath("../share/flowlang/examples"),
        executable.filePath("../Resources/share/flowlang/examples"), QString::fromUtf8(FLOWLANG_EXAMPLES_PATH)};
    for (const auto& root : roots) {
        const QFileInfo file(QDir(root).filePath(relative));
        if (file.isFile())
            return file.canonicalFilePath();
    }
    return {};
}

QLabel* heading(const QString& text, QWidget* parent, int size)
{
    auto* label = new QLabel(text, parent);
    auto font = label->font();
    font.setPointSize(size);
    font.setBold(true);
    label->setFont(font);
    return label;
}

} // namespace

void Window::buildWelcome()
{
    auto* scroll = new QScrollArea(workspace_);
    scroll->setObjectName("welcomePage");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* surface = new QWidget(scroll);
    auto* outer = new QHBoxLayout(surface);
    outer->setContentsMargins(28, 32, 28, 30);
    auto* content = new QWidget(surface);
    content->setMaximumWidth(980);
    outer->addStretch();
    outer->addWidget(content, 4);
    outer->addStretch();
    auto* layout = new QVBoxLayout(content);
    layout->setSpacing(20);

    auto* titleRow = new QHBoxLayout;
    auto* brand = new QLabel(content);
    brand->setPixmap(icon(Icon::Brand).pixmap(38, 38));
    titleRow->addWidget(brand);
    titleRow->addWidget(heading(tr("FlowLang Studio"), content, 23), 1);
    returnToProject_ = new QPushButton(tr("Back to Project"), content);
    returnToProject_->setObjectName("welcomeBackToProject");
    titleRow->addWidget(returnToProject_);
    connect(returnToProject_, &QPushButton::clicked, this, &Window::showEditor);
    layout->addLayout(titleRow);

    auto* start = new QHBoxLayout;
    const auto command = [&](const QString& title, const char* name, Icon glyph, auto handler) {
        auto* button = new QPushButton(icon(glyph), title, content);
        button->setObjectName(name);
        button->setMinimumHeight(34);
        start->addWidget(button);
        connect(button, &QPushButton::clicked, this, handler);
        return button;
    };
    command(tr("Open Project…"), "welcomeOpenProject", Icon::Folder, &Window::openProject)
        ->setToolTip(tr("Open a .project file (%1)").arg(QKeySequence(QKeySequence::Open).toString(QKeySequence::NativeText)));
    command(tr("New Project…"), "welcomeNewProject", Icon::Add, &Window::newProject)
        ->setToolTip(tr("Create a FlowLang project (%1)").arg(QKeySequence(QKeySequence::New).toString(QKeySequence::NativeText)));
    command(tr("New Game Project…"), "welcomeNewGameProject", Icon::Add, &Window::newGameProject);
    start->addStretch();
    layout->addLayout(start);

    auto* columns = new QHBoxLayout;
    columns->setSpacing(28);
    auto* recent = new QVBoxLayout;
    columns->addLayout(recent, 5);
    recent->addWidget(heading(tr("Recent Projects"), content, 15));
    recentProjects_ = new QListWidget(content);
    recentProjects_->setObjectName("welcomeRecentProjects");
    recentProjects_->setAccessibleName(tr("Recent projects"));
    recentProjects_->setMinimumHeight(265);
    recentProjects_->setMaximumHeight(350);
    recentProjects_->setContextMenuPolicy(Qt::CustomContextMenu);
    recent->addWidget(recentProjects_, 1);
    auto* actions = new QHBoxLayout;
    auto* open = new QPushButton(tr("Open"), content);
    auto* run = new QPushButton(icon(Icon::Run), tr("Open and Run"), content);
    open->setObjectName("welcomeOpenRecent");
    run->setObjectName("welcomeRunRecent");
    actions->addWidget(open);
    actions->addWidget(run);
    actions->addStretch();
    recent->addLayout(actions);
    const auto activate = [this](QListWidgetItem* item, bool runProject) {
        if (!item)
            return;
        const auto path = item->data(Qt::UserRole).toString();
        if (path.isEmpty() || !openProjectPath(path) || !runProject)
            return;
        if (hostRunEnabled())
            this->run();
        else
            showStatus(tr("The selected build profile has Run disabled."));
    };
    connect(open, &QPushButton::clicked, this, [this, activate] { activate(recentProjects_->currentItem(), false); });
    connect(run, &QPushButton::clicked, this, [this, activate] { activate(recentProjects_->currentItem(), true); });
    connect(recentProjects_, &QListWidget::itemActivated, this, [activate](QListWidgetItem* item) { activate(item, false); });
    connect(recentProjects_, &QListWidget::currentItemChanged, this, [open, run](const QListWidgetItem* item) {
        const bool available = item && item->data(Qt::UserRole + 1).toBool();
        open->setEnabled(available);
        run->setEnabled(available);
    });
    open->setEnabled(false);
    run->setEnabled(false);
    connect(recentProjects_, &QListWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        const auto* item = recentProjects_->itemAt(position);
        if (!item)
            return;
        const auto path = item->data(Qt::UserRole).toString();
        if (path.isEmpty())
            return;
        QMenu menu(this);
        auto* forget = menu.addAction(tr("Remove from Recent Projects"));
        if (menu.exec(recentProjects_->viewport()->mapToGlobal(position)) != forget)
            return;
        QSettings settings;
        auto paths = settings.value(recentKey).toStringList();
        paths.removeAll(path);
        settings.setValue(recentKey, paths);
        refreshRecentProjects();
    });

    auto* samples = new QVBoxLayout;
    columns->addLayout(samples, 3);
    samples->addWidget(heading(tr("Examples"), content, 15));
    for (const auto& example : examples) {
        const auto path = examplePath(QString::fromUtf8(example.path));
        auto* button = new QPushButton(icon(Icon::File), tr(example.title), content);
        button->setEnabled(!path.isEmpty());
        button->setToolTip(path.isEmpty() ? tr("Example files are unavailable.") : QDir::toNativeSeparators(path));
        samples->addWidget(button);
        auto* description = new QLabel(tr(example.description), content);
        description->setWordWrap(true);
        samples->addWidget(description);
        connect(button, &QPushButton::clicked, this, [this, path] { openProjectPath(path); });
    }
    samples->addStretch();
    layout->addLayout(columns);

    auto* shortcuts = new QLabel(tr("F5  Run    ·    F6  Debug    ·    F9  Toggle breakpoint"), content);
    layout->addWidget(shortcuts);
    layout->addStretch();
    scroll->setWidget(surface);
    welcome_ = scroll;
    workspace_->addWidget(welcome_);
}

void Window::showWelcome()
{
    if (!welcome_ || runner_.state() != QProcess::NotRunning || publishingBatch_)
        return;
    refreshRecentProjects();
    returnToProject_->setVisible(!projectPath_.isEmpty());
    if (workspace_->currentWidget() == welcome_)
        return;
    commitProperties();
    editorLayout_ = saveState();
    for (auto* dock : findChildren<QDockWidget*>())
        dock->hide();
    workspace_->setCurrentWidget(welcome_);
    updateActions();
}

void Window::showEditor()
{
    workspace_->setCurrentWidget(tabs_);
    if (!editorLayout_.isEmpty()) {
        restoreState(editorLayout_);
        editorLayout_.clear();
        updateDockHeaders();
    }
    updateActions();
}

void Window::refreshRecentProjects()
{
    auto* current = recentProjects_->currentItem();
    const auto selected = current ? current->data(Qt::UserRole).toString() : QString{};
    recentProjects_->clear();
    for (const auto& path : QSettings().value(recentKey).toStringList()) {
        const QFileInfo file(path);
        const bool available = file.isFile();
        auto* item = new QListWidgetItem(icon(Icon::Folder),
            tr("%1\n%2").arg(file.completeBaseName(), QDir::toNativeSeparators(file.absolutePath())), recentProjects_);
        item->setToolTip(available ? QDir::toNativeSeparators(path) :
            tr("Project file unavailable: %1").arg(QDir::toNativeSeparators(path)));
        if (!available)
            item->setText(item->text() + tr(" · unavailable"));
        item->setData(Qt::UserRole, path);
        item->setData(Qt::UserRole + 1, available);
        if (path == selected)
            recentProjects_->setCurrentItem(item);
    }
    if (recentProjects_->count() == 0) {
        auto* item = new QListWidgetItem(tr("Opened projects will appear here."), recentProjects_);
        item->setFlags(Qt::NoItemFlags);
    } else if (!recentProjects_->currentItem()) {
        recentProjects_->setCurrentRow(0);
    }
}

void Window::rememberProject()
{
    QSettings settings;
    auto paths = settings.value(recentKey).toStringList();
    paths.removeAll(projectPath_);
    paths.prepend(projectPath_);
    settings.setValue(recentKey, paths.mid(0, recentLimit));
}

bool Window::openProjectPath(const QString& path)
{
    if (path.isEmpty())
        return false;
    if (debugging_ || testSources_ || publishingBatch_ || runner_.state() != QProcess::NotRunning) {
        showStatus(tr("Stop the active session before switching projects."));
        return false;
    }
    auto project = storage::readProject(path);
    if (!project) {
        QMessageBox::warning(this, tr("Open Project"), project.error());
        refreshRecentProjects();
        return false;
    }
    if (!confirmSave())
        return false;
    useProject(path, std::move(*project));
    return true;
}

} // namespace flow::studio
