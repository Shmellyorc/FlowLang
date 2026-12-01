#include "studio/window.h"
#include "studio/dialog.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace flow::studio {

void Window::showPublishReport()
{
    if (publishedProducts_.isEmpty())
        return;
    StudioDialog dialog(this);
    dialog.setObjectName("publishReportDialog");
    dialog.setWindowTitle(tr("Publish Report"));
    const auto products = publishedProducts_;
    auto* layout = new QVBoxLayout(&dialog);
    auto* productsList = new QComboBox(&dialog);
    productsList->setObjectName("publishedProducts");
    for (const auto& product : products)
        productsList->addItem(tr("%1 · %2").arg(QFileInfo(product.destination).fileName(), product.target));
    layout->addWidget(productsList);
    auto* location = new QLabel(&dialog);
    location->setObjectName("publishedLocation");
    location->setTextFormat(Qt::PlainText);
    location->setWordWrap(true);
    location->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(location);
    auto* summary = new QLabel(&dialog);
    summary->setObjectName("publishPackSummary");
    summary->setWordWrap(true);
    layout->addWidget(summary);
    auto* items = new QTreeWidget(&dialog);
    items->setObjectName("publishedAssetList");
    items->setRootIsDecorated(false);
    items->setAlternatingRowColors(true);
    items->setHeaderLabels({tr("Packed asset"), tr("Original bytes"), tr("Stored bytes"), tr("Storage")});
    items->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int i = 1; i < items->columnCount(); ++i)
        items->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    layout->addWidget(items, 1);
    auto* controls = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* reveal = controls->addButton(tr("Reveal Output Folder"), QDialogButtonBox::ActionRole);
    auto* launch = controls->addButton(tr("Run Published Build"), QDialogButtonBox::AcceptRole);
    launch->setObjectName("runPublishedFromReport");
    const auto refresh = [&] {
        const auto& product = products[productsList->currentIndex()];
        location->setText(product.destination);
        items->clear();
        if (const auto& pack = product.pack) {
            summary->setText(tr("%1 assets · %2 original bytes · %3 archive bytes · %4 KiB chunks · %5")
                .arg(pack->files).arg(pack->unpackedBytes).arg(pack->packedBytes).arg(pack->chunkSize / 1024)
                .arg(pack->encrypted ? tr("Encrypted") : tr("Unencrypted")));
            for (const auto& asset : pack->entries)
                new QTreeWidgetItem(items, {asset.path, QString::number(asset.originalBytes),
                    QString::number(asset.storedBytes), asset.compressed ? tr("Compressed") : tr("Raw")});
        } else {
            summary->setText(tr("This output has no asset pack."));
        }
        launch->setEnabled(product.host && QFileInfo(product.executable).isExecutable() &&
            publishedRunner_.state() == QProcess::NotRunning && runner_.state() == QProcess::NotRunning);
    };
    connect(productsList, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(&publishedRunner_, &QProcess::stateChanged, &dialog, refresh);
    connect(reveal, &QPushButton::clicked, &dialog, [&] {
        const auto& product = products[productsList->currentIndex()];
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(product.destination).absolutePath()));
    });
    connect(launch, &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(controls, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(controls);
    refresh();
    dialog.resize(790, 475);
    if (dialog.exec() == QDialog::Accepted) {
        const auto& product = products[productsList->currentIndex()];
        launchPublished(product.executable, product.destination);
    }
}

void Window::runPublishedBuild()
{
    const auto product = std::find_if(publishedProducts_.crbegin(), publishedProducts_.crend(),
        [](const PublishedProduct& candidate) { return candidate.host; });
    if (product != publishedProducts_.crend())
        launchPublished(product->executable, product->destination);
}

void Window::launchPublished(const QString& executable, const QString& product)
{
    if (publishingBatch_ || publishedRunner_.state() != QProcess::NotRunning || runner_.state() != QProcess::NotRunning)
        return;
    if (!QFileInfo(executable).isExecutable()) {
        diagnosticFor("FL209", tr("The published executable is unavailable at %1.").arg(executable));
        return;
    }
    publishedRunner_.setWorkingDirectory(QFileInfo(product).absolutePath());
    publishedOutputDecoder_.resetState();
    outputDock_->show();
    outputDock_->raise();
    writeOutput(tr("Running published build %1\n").arg(product));
    showStatus(tr("Running published build…"));
    publishedRunner_.start(executable, QStringList{});
    publishedRunner_.closeWriteChannel();
}

} // namespace flow::studio
