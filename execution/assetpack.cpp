#include "execution/assetpack.h"
#include "runtime/assetpack.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryFile>
#include <QtEndian>

#include <algorithm>
#include <monocypher.h>
#include <zstd.h>

namespace flow::publishing {
namespace {

struct Chunk {
    quint32 rawSize;
    quint32 compressedSize;
    quint32 crc;
};

struct Entry {
    QByteArray path;
    QString source;
    qint64 size;
    std::vector<Chunk> chunks;
};

uint8_t* bytes(QByteArray& value) { return reinterpret_cast<uint8_t*>(value.data()); }
const uint8_t* bytes(const QByteArray& value) { return reinterpret_cast<const uint8_t*>(value.constData()); }

template<typename Integer>
void append(QByteArray& output, Integer value)
{
    char buffer[sizeof(value)];
    qToLittleEndian(value, buffer);
    output.append(buffer, sizeof(buffer));
}

QString packText(const char* message)
{
    return QCoreApplication::translate("AssetPack", message);
}

} // namespace

QByteArray randomPackBytes(qsizetype size)
{
    QByteArray result;
    result.reserve(size);
    while (result.size() < size)
        append(result, QRandomGenerator::system()->generate());
    result.truncate(size);
    return result;
}

std::expected<PackReport, QString> writeAssetPack(const QString& output, const QString& projectRoot,
    const std::vector<std::string>& files, int chunkSize, const QByteArray& key)
{
    if (chunkSize < 4096 || chunkSize > FLOW_PACK_MAX_CHUNK || (!key.isEmpty() && key.size() != FLOW_PACK_KEY_SIZE))
        return std::unexpected(packText("Invalid asset pack settings."));
    const QDir root(QFileInfo(projectRoot).canonicalFilePath());
    const auto rootPrefix = root.absolutePath() + '/';
    std::vector<Entry> entries;
    QSet<QString> portableNames;
    PackReport report;
    quint64 indexSize = 0;
    for (const auto& name : files) {
        const auto relative = QString::fromStdString(name);
        const QFileInfo input(root.filePath(relative));
        const auto canonical = input.canonicalFilePath();
        const auto folded = relative.normalized(QString::NormalizationForm_C).toCaseFolded();
        if (!input.isFile() || canonical.isEmpty() || !canonical.startsWith(rootPrefix) ||
            QDir::isAbsolutePath(relative) || QDir::cleanPath(relative) != relative ||
            relative.contains(QChar(92)) || portableNames.contains(folded))
            return std::unexpected(packText("Invalid, missing, or duplicate published asset: %1").arg(relative));
        portableNames.insert(folded);
        const auto path = relative.toUtf8();
        const auto size = input.size();
        const auto count = size / chunkSize + (size % chunkSize != 0);
        indexSize += 16 + path.size() + quint64(count) * FLOW_PACK_CHUNK_DESCRIPTOR_SIZE;
        if (indexSize > FLOW_PACK_MAX_INDEX)
            return std::unexpected(packText("The asset pack index is too large."));
        report.unpackedBytes += size;
        entries.push_back({path, canonical, size});
    }
    std::ranges::sort(entries, {}, &Entry::path);
    QSaveFile pack(output);
    if (!pack.open(QIODevice::WriteOnly) || !pack.seek(FLOW_PACK_HEADER_SIZE + indexSize))
        return std::unexpected(pack.errorString());
    const auto prefix = randomPackBytes(FLOW_PACK_NONCE_PREFIX_SIZE);
    const bool encrypted = !key.isEmpty();
    report.encrypted = encrypted;
    report.chunkSize = chunkSize;
    const auto tagSize = encrypted ? FLOW_PACK_TAG_SIZE : 0;
    QByteArray index;
    index.reserve(indexSize);
    QByteArray compressed(ZSTD_compressBound(chunkSize), Qt::Uninitialized);
    quint64 record = 1;
    for (auto& entry : entries) {
        QFile input(entry.source);
        if (!input.open(QIODevice::ReadOnly))
            return std::unexpected(input.errorString());
        QTemporaryFile trial(QFileInfo(output).absoluteDir().filePath(".asset-trial-XXXXXX"));
        if (!trial.open())
            return std::unexpected(trial.errorString());
        qint64 rawBytes = 0;
        for (;;) {
            const auto raw = input.read(chunkSize);
            if (input.error() != QFileDevice::NoError)
                return std::unexpected(input.errorString());
            if (raw.isEmpty())
                break;
            const auto size = ZSTD_compress(compressed.data(), compressed.size(), raw.constData(), raw.size(), 3);
            if (ZSTD_isError(size))
                return std::unexpected(packText("Could not compress %1.").arg(QString::fromUtf8(entry.path)));
            if (trial.write(compressed.constData(), size) != qint64(size))
                return std::unexpected(trial.errorString());
            rawBytes += raw.size();
            entry.chunks.push_back({quint32(raw.size()), quint32(size), flow_pack_crc(bytes(raw), raw.size())});
        }
        if (rawBytes != entry.size || !input.seek(0) || !trial.seek(0))
            return std::unexpected(packText("Asset changed during publish: %1").arg(QString::fromUtf8(entry.path)));
        const bool useCompression = trial.size() < rawBytes;
        report.entries.append({QString::fromUtf8(entry.path), rawBytes,
            (useCompression ? trial.size() : rawBytes) + qint64(entry.chunks.size()) * tagSize, useCompression});
        append(index, quint32(entry.path.size()));
        append(index, quint32(entry.chunks.size()));
        append(index, quint64(rawBytes));
        index.append(entry.path);
        for (const auto& chunk : entry.chunks) {
            auto& source = useCompression ? static_cast<QFileDevice&>(trial) : static_cast<QFileDevice&>(input);
            const auto storedSize = useCompression ? chunk.compressedSize : chunk.rawSize;
            auto stored = source.read(storedSize);
            if (stored.size() != storedSize ||
                (!useCompression && flow_pack_crc(bytes(stored), stored.size()) != chunk.crc))
                return std::unexpected(packText("Asset changed during publish: %1").arg(QString::fromUtf8(entry.path)));
            append(index, quint64(pack.pos()));
            append(index, storedSize);
            append(index, chunk.rawSize);
            append(index, chunk.crc);
            append(index, quint32(useCompression));
            uint8_t tag[FLOW_PACK_TAG_SIZE];
            if (encrypted) {
                uint8_t nonce[24];
                flow_pack_nonce(nonce, bytes(prefix), record);
                crypto_aead_lock(bytes(stored), tag, bytes(key), nonce, nullptr, 0, bytes(stored), stored.size());
            }
            ++record;
            if (pack.write(stored) != stored.size() ||
                (encrypted && pack.write(reinterpret_cast<const char*>(tag), tagSize) != tagSize))
                return std::unexpected(pack.errorString());
        }
    }
    report.packedBytes = pack.pos();
    report.files = entries.size();
    QByteArray header(FLOW_PACK_MAGIC, 8);
    append(header, quint32(encrypted));
    append(header, quint32(entries.size()));
    append(header, quint32(index.size()));
    append(header, flow_pack_crc(bytes(index), index.size()));
    header += prefix;
    QByteArray tag(FLOW_PACK_TAG_SIZE, '\0');
    if (encrypted) {
        uint8_t nonce[24];
        flow_pack_nonce(nonce, bytes(prefix), 0);
        crypto_aead_lock(bytes(index), bytes(tag), bytes(key), nonce, bytes(header), header.size(), bytes(index), index.size());
    }
    header += tag;
    if (index.size() != qsizetype(indexSize) || !pack.seek(0) || pack.write(header) != header.size() ||
        pack.write(index) != index.size() || !pack.commit())
        return std::unexpected(pack.errorString());
    return report;
}

} // namespace flow::publishing
