#pragma once

#include "compiler/native.h"
#include "execution/assetpack.h"

#include <QStringList>
#include <QTemporaryDir>

#include <memory>

namespace flow::publishing {

struct LinkCommand {
    QString driver;
    QStringList arguments;
};

struct StagedPublish {
    std::unique_ptr<QTemporaryDir> directory;
    QString destination;
    QString executable;
    QString driver;
    QStringList arguments;
    QString packName;
    QByteArray packKey;
    int packChunkKiB = 256;
    std::optional<PackReport> packReport;
    QList<LinkCommand> nextLinks;
    std::unique_ptr<QTemporaryDir> secondaryDirectory;
    QString bundleRoot;
    QString iconSource;
    QString moltenVkLibrary;
    QString moltenVkLicense;
    QString targetId;
    bool runnableOnHost = false;
};

QString destinationFor(const PublishTarget& target, QString path, bool macBundle = false);
bool isMacBundle(const PublishTarget& target, const Project::BuildProfile* profile);
QString rendererIssue(const PublishTarget& target, GameRenderer renderer, bool macBundle = false, const QString& kits = {});
bool canPublishTo(const QString& destination, const QString& manifest, const QStringList& sourcePaths, bool bundle = false);
std::expected<StagedPublish, QString> prepare(const Program& program, const PublishTarget& target,
                                              const QString& destination, const QString& kits = {},
                                              const Project* project = nullptr,
                                              const Project::BuildProfile* profile = nullptr);
std::expected<void, QString> install(const StagedPublish& staged);
std::expected<void, QString> planAssets(StagedPublish& staged, const Project& project, const QString& manifest);
QString publishedExecutable(const StagedPublish& staged);
QString runnerPath();
QString compilerDriver();

} // namespace flow::publishing
