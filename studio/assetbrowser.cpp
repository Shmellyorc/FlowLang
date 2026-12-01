#include "studio/window.h"
#include "studio/dialog.h"

#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHeaderView>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMimeDatabase>
#include <QPixmapCache>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace flow::studio {
namespace {

class AssetRow final : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;

    bool operator<(const QTreeWidgetItem& other) const override
    {
        if (treeWidget()->sortColumn() == 2)
            return data(2, Qt::UserRole).toLongLong() < other.data(2, Qt::UserRole).toLongLong();
        return QTreeWidgetItem::operator<(other);
    }
};

QIcon thumbnail(const QFileInfo& file)
{
    const auto cacheKey = QStringLiteral("flow-asset:%1:%2:%3").arg(file.absoluteFilePath())
        .arg(file.lastModified().toMSecsSinceEpoch()).arg(file.size());
    QPixmap cached;
    if (QPixmapCache::find(cacheKey, &cached))
        return QIcon(cached);
    QImageReader reader(file.absoluteFilePath());
    const auto size = reader.size();
    if (!size.isValid())
        return icon(Icon::File);
    reader.setAutoTransform(true);
    reader.setScaledSize(size.scaled({56, 48}, Qt::KeepAspectRatio));
    const auto preview = reader.read();
    if (preview.isNull())
        return icon(Icon::File);
    cached = QPixmap::fromImage(preview);
    QPixmapCache::insert(cacheKey, cached);
    return QIcon(cached);
}

} // namespace

AssetKind Window::assetKindFor(const QString& path) const
{
    const auto extension = QFileInfo(path).suffix().toLower();
    if (extension == "fnt" || extension == "ttf" || extension == "otf" || extension == "ttc" ||
        extension == "woff" || extension == "woff2")
        return AssetKind::Font;
    const auto mime = QMimeDatabase().mimeTypeForFile(path, QMimeDatabase::MatchExtension).name();
    if (mime.startsWith("image/"))
        return AssetKind::Image;
    if (mime.startsWith("audio/"))
        return AssetKind::Audio;
    return AssetKind::Any;
}

void Window::browseAssets()
{
    if (projectPath_.isEmpty())
        return;
    StudioDialog dialog(this);
    dialog.setObjectName("assetBrowser");
    dialog.setWindowTitle(tr("Project Assets"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* search = new QLineEdit(&dialog);
    search->setObjectName("assetBrowserSearch");
    search->setPlaceholderText(tr("Search by filename, folder, or type"));
    search->setClearButtonEnabled(true);
    layout->addWidget(search);
    auto* list = new QTreeWidget(&dialog);
    list->setObjectName("assetBrowserList");
    list->setRootIsDecorated(false);
    list->setAlternatingRowColors(true);
    list->setIconSize({56, 48});
    list->setHeaderLabels({tr("Asset"), tr("Project path"), tr("Size"), tr("Type")});
    list->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    list->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    list->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    layout->addWidget(list, 1);
    auto* count = new QLabel(&dialog);
    layout->addWidget(count);

    for (const auto& relative : registeredAssets()) {
        const QFileInfo file(sheetPath(relative.toStdString()));
        const auto kind = assetKindFor(relative);
        const auto type = kind == AssetKind::Image ? tr("Image") : kind == AssetKind::Audio ? tr("Audio") :
            kind == AssetKind::Font ? tr("Font") : tr("File");
        auto* item = new AssetRow(list, {file.fileName(), relative,
            file.isFile() ? QLocale().formattedDataSize(file.size()) : tr("Missing"), type});
        item->setData(2, Qt::UserRole, file.isFile() ? file.size() : -1);
        item->setData(0, Qt::UserRole, file.absoluteFilePath());
        item->setData(0, Qt::UserRole + 1, kind == AssetKind::Image && file.isFile());
        item->setIcon(0, icon(kind == AssetKind::Image ? Icon::Panels : kind == AssetKind::Font ? Icon::Text : Icon::File));
        item->setToolTip(0, relative);
    }
    list->setSortingEnabled(true);
    list->sortByColumn(0, Qt::AscendingOrder);
    const auto filter = [&] {
        const auto query = search->text().trimmed();
        int visible = 0;
        QTreeWidgetItem* first = nullptr;
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            auto* item = list->topLevelItem(i);
            const bool match = item->text(1).contains(query, Qt::CaseInsensitive) ||
                item->text(3).contains(query, Qt::CaseInsensitive);
            item->setHidden(!match);
            if (match) {
                if (!first)
                    first = item;
                ++visible;
            }
        }
        if (!list->currentItem() || list->currentItem()->isHidden())
            list->setCurrentItem(first);
        count->setText(tr("%1 of %2 assets").arg(visible).arg(list->topLevelItemCount()));
    };
    // Decode a few images at a time and only for visible rows.
    QTimer previews(&dialog);
    previews.setInterval(40);
    connect(&previews, &QTimer::timeout, &dialog, [list] {
        auto* item = list->itemAt(10, 0);
        if (!item)
            return;
        int loaded = 0;
        for (; item && loaded < 6; item = list->itemBelow(item)) {
            const auto rect = list->visualItemRect(item);
            if (rect.top() >= list->viewport()->height())
                break;
            if (!item->data(0, Qt::UserRole + 1).toBool())
                continue;
            item->setData(0, Qt::UserRole + 1, false);
            item->setIcon(0, thumbnail(QFileInfo(item->data(0, Qt::UserRole).toString())));
            ++loaded;
        }
    });
    connect(search, &QLineEdit::textChanged, &dialog, filter);
    auto* controls = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* show = controls->addButton(tr("Preview"), QDialogButtonBox::ActionRole);
    auto* uses = controls->addButton(tr("Find Uses"), QDialogButtonBox::ActionRole);
    show->setObjectName("assetBrowserPreview");
    uses->setObjectName("assetBrowserFindUses");
    const auto selection = [list, show, uses] {
        auto* item = list->currentItem();
        show->setEnabled(item && QFileInfo::exists(item->data(0, Qt::UserRole).toString()));
        uses->setEnabled(item);
    };
    connect(list, &QTreeWidget::currentItemChanged, &dialog, selection);
    connect(show, &QPushButton::clicked, &dialog, [this, list] {
        if (auto* item = list->currentItem())
            previewAsset(item->data(0, Qt::UserRole).toString());
    });
    connect(uses, &QPushButton::clicked, &dialog, [this, list, &dialog] {
        if (auto* item = list->currentItem()) {
            const auto path = item->text(1);
            dialog.accept();
            // The selected reference opens its editor after the browser closes.
            QTimer::singleShot(0, this, [this, path] { findAssetUses(path); });
        }
    });
    connect(list, &QTreeWidget::itemActivated, show, &QPushButton::click);
    connect(controls, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(controls);
    filter();
    selection();
    search->setFocus();
    previews.start();
    dialog.resize(800, 520);
    dialog.exec();
}

} // namespace flow::studio
