#pragma once

#include <QIcon>
#include <array>
#include <string_view>

class QPainter;

namespace flow::studio {

enum class Icon {
    Brand, File, Folder, Save, Undo, Redo, Run, Stop, Build, Publish, Settings,
    Panels, Output, Warning, Close, Float, Comment, Globe, Flag, Compare, Print,
    Number, Text, Boolean, Add, Copy, Chevron, Inspect, Function, Convert, Json,
    ChevronDown, ChevronUp, ChevronLeft, Info, Help, Minimize, Maximize, Pause, Pencil, Eraser, Dropper, Hand, Eye, EyeOff, Grid, Select, Rectangle, Ellipse, Line, Fill, Move, Previous, Next, Fit
};

inline constexpr std::array blockBadges{
    std::pair{std::string_view{"number"}, Icon::Number}, std::pair{std::string_view{"text"}, Icon::Text},
    std::pair{std::string_view{"boolean"}, Icon::Boolean}, std::pair{std::string_view{"console"}, Icon::Print},
    std::pair{std::string_view{"function"}, Icon::Function}, std::pair{std::string_view{"collection"}, Icon::Panels}
};

QIcon icon(Icon glyph);
void paintIcon(QPainter& painter, const QRectF& bounds, Icon glyph, const QColor& ink);

} // namespace flow::studio
