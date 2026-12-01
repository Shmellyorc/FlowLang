#pragma once

#include "document/data.h"
#include "document/uilayout.h"

class QWidget;

namespace flow::studio {
bool editUiLayout(QWidget* parent, const QString& path, const QString& folder, ui::File file,
                  const std::vector<data::File>& skins, const QString& selectedTemplate = {});
} // namespace flow::studio
