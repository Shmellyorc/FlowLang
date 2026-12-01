#include "studio/window.h"
#include "studio/dialog.h"
#include "compiler/target.h"
#include "execution/publish.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace flow::studio {

namespace {
const auto profilePrefix = QStringLiteral("profile:");
}

const Project::BuildProfile* Window::activeBuildProfile() const
{
    const auto key = publishTarget_->currentData().toString();
    if (!key.startsWith(profilePrefix))
        return nullptr;
    const auto name = key.sliced(profilePrefix.size()).toStdString();
    const auto profile = std::ranges::find(project_.buildProfiles, name, &Project::BuildProfile::name);
    return profile == project_.buildProfiles.end() ? nullptr : &*profile;
}

std::vector<std::string> Window::selectedBuildTargets() const
{
    if (const auto* profile = activeBuildProfile())
        return profile->targets;
    if (const auto target = publishTarget_->currentData().toString(); !target.isEmpty())
        return {target.toStdString()};
    return {};
}

bool Window::hostRunEnabled() const
{
    const auto* profile = activeBuildProfile();
    return !profile || profile->runOnHost;
}

QString Window::buildTargetPreference() const
{
    return QStringLiteral("buildTargets/") + QString::fromLatin1(QByteArray::fromStdString(project_.id).toHex());
}

QString Window::rendererSupportText(const PublishTarget& target, bool macBundle) const
{
    QStringList lines;
    for (const auto renderer : {GameRenderer::OpenGL, GameRenderer::Vulkan}) {
        const auto name = renderer == GameRenderer::OpenGL ? QStringLiteral("OpenGL") : QStringLiteral("Vulkan");
        const auto issue = publishing::rendererIssue(target, renderer, macBundle);
        lines.push_back(issue.isEmpty() ? tr("%1 is available in the publishing kit.").arg(name)
            : tr("%1 · %2").arg(name, issue));
    }
    return lines.join(u'\n');
}

void Window::refreshBuildTargetSupport()
{
    QStringList details;
    const auto* profile = activeBuildProfile();
    for (const auto& id : selectedBuildTargets()) {
        if (const auto* target = findPublishTarget(id)) {
            const auto bundle = publishing::isMacBundle(*target, profile);
            details.push_back(QString::fromUtf8(target->label) + u'\n' + rendererSupportText(*target, bundle));
        }
    }
    publishTarget_->setToolTip(details.isEmpty() ? tr("Choose a platform or build profile for Build and Publish.")
        : details.join(QStringLiteral("\n\n")));
}

void Window::refreshBuildTargets(const QString& selection)
{
    const QSignalBlocker blocker(publishTarget_);
    publishTarget_->clear();
    for (const auto& target : publishTargets()) {
        publishTarget_->addItem(QString::fromUtf8(target.label), QString::fromUtf8(target.id));
        publishTarget_->setItemData(publishTarget_->count() - 1, rendererSupportText(target), Qt::ToolTipRole);
    }
    if (!project_.buildProfiles.empty()) {
        publishTarget_->insertSeparator(publishTarget_->count());
        for (const auto& profile : project_.buildProfiles) {
            const auto name = QString::fromStdString(profile.name);
            publishTarget_->addItem(name, profilePrefix + name);
        }
    }
    const auto index = selection.isEmpty() ? -1 : publishTarget_->findData(selection);
    if (!projectPath_.isEmpty()) {
        publishTarget_->insertSeparator(publishTarget_->count());
        publishTarget_->addItem(icon(Icon::Settings), tr("Configure Build Profiles…"));
        publishTarget_->setItemData(publishTarget_->count() - 1, true, Qt::UserRole + 1);
    }
    if (index >= 0)
        publishTarget_->setCurrentIndex(index);
    else if (const auto* host = hostPublishTarget())
        publishTarget_->setCurrentIndex(publishTarget_->findData(QString::fromUtf8(host->id)));
    refreshBuildTargetSupport();
}

void Window::editBuildProfiles()
{
    if (projectPath_.isEmpty() || publishingBatch_ || debugging_)
        return;
    auto updated = project_;
    auto& profiles = updated.buildProfiles;
    StudioDialog dialog(this);
    dialog.setWindowTitle(tr("Build Profiles"));
    dialog.setObjectName("buildProfilesDialog");
    auto* layout = new QVBoxLayout(&dialog);
    auto* columns = new QHBoxLayout;
    auto* sidebar = new QVBoxLayout;
    auto* list = new QListWidget(&dialog);
    list->setObjectName("buildProfileList");
    for (const auto& profile : profiles)
        list->addItem(QString::fromStdString(profile.name));
    sidebar->addWidget(list, 1);
    auto* profileCommands = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add Profile"), &dialog);
    add->setObjectName("addBuildProfile");
    auto* remove = new QPushButton(tr("Remove"), &dialog);
    profileCommands->addWidget(add);
    profileCommands->addWidget(remove);
    sidebar->addLayout(profileCommands);
    columns->addLayout(sidebar, 2);
    auto* details = new QWidget(&dialog);
    auto* form = new QFormLayout(details);
    auto* name = new QLineEdit(details);
    name->setObjectName("buildProfileName");
    form->addRow(tr("Name"), name);
    std::vector<std::pair<std::string, QCheckBox*>> targets;
    auto* choices = new QVBoxLayout;
    for (const auto& target : publishTargets()) {
        auto* box = new QCheckBox(QString::fromUtf8(target.label), details);
        box->setObjectName(QString::fromUtf8(target.id));
        choices->addWidget(box);
        targets.emplace_back(target.id, box);
    }
    form->addRow(tr("Build and publish"), choices);
    auto* run = new QCheckBox(tr("Enable Run, Debug, and Profile on this computer"), details);
    run->setObjectName("buildProfileHostRun");
    form->addRow(run);
    auto* chunkSize = new QSpinBox(details);
    chunkSize->setObjectName("buildProfileAssetChunkSize");
    chunkSize->setRange(4, 16384);
    chunkSize->setSuffix(tr(" KiB"));
    form->addRow(tr("Publish asset chunk size"), chunkSize);
    auto* encrypted = new QCheckBox(tr("Encrypt published asset packs"), details);
    encrypted->setObjectName("buildProfileEncryptAssetPack");
    form->addRow(encrypted);
    auto* tabs = new QTabWidget(&dialog);
    tabs->addTab(details, tr("Build and Publish"));
    auto* macPage = new QWidget(tabs);
    tabs->addTab(macPage, tr("macOS Bundle"));
    auto* macDetails = new QFormLayout(macPage);
    auto* bundle = new QCheckBox(tr("Publish as an app bundle"), macPage);
    auto* universal = new QCheckBox(tr("Universal (Intel and Apple Silicon)"), macPage);
    macDetails->addRow(bundle);
    macDetails->addRow(universal);
    using MacBundle = Project::BuildProfile::MacBundle;
    std::vector<std::pair<QLineEdit*, std::string MacBundle::*>> metadata;
    const auto field = [&](const QString& label, std::string MacBundle::*member) {
        auto* edit = new QLineEdit(macPage);
        macDetails->addRow(label, edit);
        metadata.emplace_back(edit, member);
    };
    field(tr("Display name"), &MacBundle::displayName);
    field(tr("Bundle identifier"), &MacBundle::identifier);
    field(tr("Version"), &MacBundle::version);
    field(tr("Minimum macOS version"), &MacBundle::minimumVersion);
    field(tr("Icon path (.icns)"), &MacBundle::icon);
    columns->addWidget(tabs, 3);
    layout->addLayout(columns);
    auto* error = new QLabel(&dialog);
    error->setWordWrap(true);
    error->setTextFormat(Qt::PlainText);
    error->hide();
    layout->addWidget(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);

    const auto current = [&]() -> Project::BuildProfile* {
        const auto index = list->currentRow();
        return index < 0 ? nullptr : &profiles[index];
    };
    const auto load = [&] {
        const auto* profile = current();
        tabs->setEnabled(profile != nullptr);
        remove->setEnabled(profile != nullptr);
        const QSignalBlocker nameSignals(name);
        name->setText(profile ? QString::fromStdString(profile->name) : QString{});
        const QSignalBlocker runSignals(run);
        run->setChecked(profile && profile->runOnHost);
        const QSignalBlocker chunkSignals(chunkSize);
        const QSignalBlocker encryptionSignals(encrypted);
        chunkSize->setValue(profile ? profile->packChunkKiB : 256);
        encrypted->setChecked(profile && profile->encryptPack);
        const QSignalBlocker bundleSignals(bundle);
        const QSignalBlocker universalSignals(universal);
        bundle->setChecked(profile && profile->macBundle.enabled);
        universal->setChecked(profile && profile->macBundle.universal);
        const bool bundleEnabled = profile && profile->macBundle.enabled;
        universal->setEnabled(bundleEnabled);
        for (const auto& [edit, member] : metadata) {
            const QSignalBlocker fieldSignals(edit);
            edit->setText(profile ? QString::fromStdString(profile->macBundle.*member) : QString{});
            edit->setEnabled(bundleEnabled);
        }
        for (const auto& [id, box] : targets) {
            const QSignalBlocker targetSignals(box);
            box->setChecked(profile && std::ranges::find(profile->targets, id) != profile->targets.end());
        }
        error->hide();
    };
    connect(list, &QListWidget::currentRowChanged, &dialog, load);
    connect(name, &QLineEdit::textChanged, &dialog, [&] {
        if (auto* profile = current()) {
            profile->name = name->text().trimmed().toStdString();
            list->currentItem()->setText(name->text());
        }
    });
    connect(run, &QCheckBox::toggled, &dialog, [&](bool enabled) {
        if (auto* profile = current())
            profile->runOnHost = enabled;
    });
    connect(chunkSize, &QSpinBox::valueChanged, &dialog, [&](int value) {
        if (auto* profile = current())
            profile->packChunkKiB = value;
    });
    connect(encrypted, &QCheckBox::toggled, &dialog, [&](bool enabled) {
        if (auto* profile = current())
            profile->encryptPack = enabled;
    });
    connect(bundle, &QCheckBox::toggled, &dialog, [&](bool enabled) {
        if (auto* profile = current())
            profile->macBundle.enabled = enabled;
        universal->setEnabled(enabled);
        for (const auto& [edit, member] : metadata)
            edit->setEnabled(enabled);
    });
    connect(universal, &QCheckBox::toggled, &dialog, [&](bool enabled) {
        if (auto* profile = current())
            profile->macBundle.universal = enabled;
    });
    for (const auto& [edit, member] : metadata)
        connect(edit, &QLineEdit::textChanged, &dialog, [&, member](const QString& value) {
            if (auto* profile = current())
                profile->macBundle.*member = value.trimmed().toStdString();
        });
    for (const auto& [id, box] : targets)
        connect(box, &QCheckBox::toggled, &dialog, [&, id](bool enabled) {
            if (auto* profile = current()) {
                if (enabled)
                    profile->targets.push_back(id);
                else
                    std::erase(profile->targets, id);
            }
        });
    connect(add, &QPushButton::clicked, &dialog, [&] {
        auto label = tr("New Profile").toStdString();
        for (int suffix = 2; std::ranges::find(profiles, label, &Project::BuildProfile::name) != profiles.end(); ++suffix)
            label = tr("New Profile %1").arg(suffix).toStdString();
        auto chosen = selectedBuildTargets();
        if (chosen.empty())
            chosen.push_back(std::string(publishTargets().front().id));
        profiles.push_back({label, std::move(chosen)});
        list->addItem(QString::fromStdString(label));
        list->setCurrentRow(list->count() - 1);
        name->setFocus();
        name->selectAll();
    });
    connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (const auto row = list->currentRow(); row >= 0) {
            profiles.erase(profiles.begin() + row);
            delete list->takeItem(row);
            load();
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (auto saved = storage::write(projectPath_, updated); !saved) {
            error->setText(saved.error());
            error->show();
            return;
        }
        dialog.accept();
    });
    if (const auto* active = activeBuildProfile())
        list->setCurrentRow(active - project_.buildProfiles.data());
    else if (!profiles.empty())
        list->setCurrentRow(0);
    load();
    dialog.resize(QSize(650, 360).boundedTo(dialog.screen()->availableGeometry().size() * 0.9));
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto selected = current() ? profilePrefix + QString::fromStdString(current()->name) : QString{};
    project_ = std::move(updated);
    refreshBuildTargets(selected);
    QSettings().setValue(buildTargetPreference(), publishTarget_->currentData());
    updateActions();
    showStatus(tr("Build profiles saved."));
}

} // namespace flow::studio
