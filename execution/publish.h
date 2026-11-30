#pragma once

#include "compiler/native.h"

#include <QStringList>
#include <QTemporaryDir>

#include <memory>

namespace flow::publishing {

struct StagedPublish {
    std::unique_ptr<QTemporaryDir> directory;
    QString destination;
    QString executable;
    QString driver;
    QStringList arguments;
};

QString destinationFor(const PublishTarget& target, QString path);
bool canPublishTo(const QString& destination, const QString& manifest, const QStringList& sourcePaths);
std::expected<StagedPublish, QString> prepare(const Program& program, const PublishTarget& target,
                                              const QString& destination, const QString& kits = {});
std::expected<void, QString> install(const StagedPublish& staged);
QString runnerPath();

} // namespace flow::publishing
