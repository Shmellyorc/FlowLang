#pragma once

#include "compiler/native.h"

#include <QByteArray>
#include <QString>

#include <optional>

namespace flow::execution {

std::optional<JitObjectCache> projectJitCache(const QString& folder, const QString& manifest,
    const QByteArray& sourceKey, const Program& program);

} // namespace flow::execution
