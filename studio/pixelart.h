#pragma once

#include <QString>

#include <functional>

class QWidget;

namespace flow::studio {

void editPixelArt(QWidget& parent, const QString& source, const QString& projectFolder,
                  const std::function<void(const QString&)>& saved);

} // namespace flow::studio
