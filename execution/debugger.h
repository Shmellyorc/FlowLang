#pragma once

#include "compiler/native.h"

#include <QJsonArray>

namespace flow::execution {

std::expected<int, std::string> interactive(const Program& program, const RuntimeSymbols& runtime,
                                      const QJsonArray& breakpoints);

} // namespace flow::execution
