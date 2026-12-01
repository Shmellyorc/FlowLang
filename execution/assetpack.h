#pragma once

#include <QByteArray>
#include <QString>
#include <QList>
#include <expected>

#include "document/document.h"

namespace flow::publishing {

struct PackedAsset {
    QString path;
    qint64 originalBytes = 0;
    qint64 storedBytes = 0;
    bool compressed = false;
};

struct PackReport {
    qint64 unpackedBytes = 0;
    qint64 packedBytes = 0;
    qsizetype files = 0;
    QList<PackedAsset> entries;
    bool encrypted = false;
    int chunkSize = 0;
};

std::expected<PackReport, QString> writeAssetPack(const QString& output, const QString& projectRoot,
    const std::vector<std::string>& files, int chunkSize, const QByteArray& key);
QByteArray randomPackBytes(qsizetype size);

} // namespace flow::publishing
