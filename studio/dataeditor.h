#pragma once

#include "document/data.h"

#include <utility>

class QWidget;

namespace flow::studio {

bool editDataFile(QWidget* parent, const QString& path, const QString& projectFolder, data::File file,
                  const QStringList& assets, const QStringList& scenes, bool create = false,
                  const QString& initialTable = {}, int initialRow = -1);
std::pair<QString, int> dataProblemLocation(QStringView message);
data::File newDataFile(const QString& name);

} // namespace flow::studio
