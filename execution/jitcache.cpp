#include "execution/jitcache.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>

namespace flow::execution {
namespace {

constexpr int entryLimit = 8;
constexpr auto hashAlgorithm = QCryptographicHash::Blake2b_256;

bool hashFile(QCryptographicHash& hash, const QString& path)
{
    QFile file(path);
    QCryptographicHash contents(hashAlgorithm);
    if (!file.open(QIODevice::ReadOnly) || !contents.addData(&file))
        return false;
    hash.addData(contents.resultView());
    return true;
}

struct ProjectCache {
    QDir directory;
    QString prefix;
    QByteArray fingerprint;

    QString path(std::string_view target) const
    {
        QCryptographicHash hash(hashAlgorithm);
        hash.addData(fingerprint);
        hash.addData(QByteArrayView(target.data(), qsizetype(target.size())));
        return directory.filePath(prefix + QString::fromLatin1(hash.result().toHex()) + ".jit");
    }

    std::string load(std::string_view target) const
    {
        QLockFile lock(directory.filePath(prefix + "lock"));
        if (!lock.tryLock(0))
            return {};
        const auto filename = path(target);
        const QFileInfo info(filename);
        QFile file(filename);
        if (!info.isFile() || info.isSymLink() ||
            (!file.open(QIODevice::ReadWrite) && !file.open(QIODevice::ReadOnly)))
            return {};
        const auto checksum = file.read(QCryptographicHash::hashLength(hashAlgorithm));
        const auto object = file.readAll();
        if (object.isEmpty() || checksum != QCryptographicHash::hash(object, hashAlgorithm))
            return {};
        file.setFileTime(QDateTime::currentDateTimeUtc(), QFileDevice::FileModificationTime);
        return object.toStdString();
    }

    void store(std::string_view target, std::string_view object) const
    {
        QLockFile lock(directory.filePath(prefix + "lock"));
        if (!lock.tryLock(0))
            return;
        const auto filename = path(target);
        if (QFileInfo(filename).isSymLink())
            return;
        QSaveFile file(filename);
        const QByteArrayView bytes(object.data(), qsizetype(object.size()));
        const auto checksum = QCryptographicHash::hash(bytes, hashAlgorithm);
        if (!file.open(QIODevice::WriteOnly) || file.write(checksum) != checksum.size() ||
            file.write(bytes.data(), bytes.size()) != bytes.size() || !file.commit())
            return;

        const QRegularExpression entryPattern("^" + prefix + "[0-9a-f]{64}\\.jit$");
        auto entries = directory.entryInfoList(QDir::Files | QDir::NoSymLinks, QDir::Time | QDir::Name);
        // Keep the entry just written even on filesystems with coarse timestamps.
        entries.removeIf([&](const QFileInfo& entry) {
            return entry.absoluteFilePath() == filename || !entryPattern.match(entry.fileName()).hasMatch();
        });
        for (qsizetype i = entryLimit - 1; i < entries.size(); ++i)
            QFile::remove(entries[i].absoluteFilePath());
    }
};

} // namespace

std::optional<JitObjectCache> projectJitCache(const QString& folder, const QString& manifest,
    const QByteArray& sourceKey, const Program& program)
{
    const QDir project(folder);
    const auto cachePath = project.filePath(".flowlang/cache");
    if (QFileInfo(project.filePath(".flowlang")).isSymLink() || QFileInfo(cachePath).isSymLink() ||
        !QDir().mkpath(cachePath))
        return std::nullopt;

    QCryptographicHash hash(hashAlgorithm);
    hash.addData("flowlang-jit-object-v1");
    if (!hashFile(hash, QCoreApplication::applicationFilePath()))
        return std::nullopt;
    const auto* host = hostPublishTarget();
    if (!host)
        return std::nullopt;
    for (const auto& module : program.nativeModules) {
        const auto& artifacts = module.binding.artifacts;
        const auto artifact = std::ranges::find(artifacts, host->id, &NativeArtifact::target);
        if (artifact != artifacts.end() && !artifact->library.empty() &&
            !hashFile(hash, QString::fromStdString(artifact->library)))
            return std::nullopt;
    }
    hash.addData(sourceKey);
    const auto prefix = QCryptographicHash::hash(manifest.toUtf8(), hashAlgorithm).toHex().left(24);
    const ProjectCache cache{QDir(cachePath), QString::fromLatin1(prefix) + '-', hash.result()};
    return JitObjectCache{
        [cache](std::string_view target) { return cache.load(target); },
        [cache](std::string_view target, std::string_view object) { cache.store(target, object); }
    };
}

} // namespace flow::execution
