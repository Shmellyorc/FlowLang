#pragma once

#include <QIcon>

class QPainter;

namespace flow::studio {

enum class Icon {
    Brand, File, Folder, Save, Undo, Redo, Run, Stop, Build, Publish, Settings,
    Panels, Output, Warning, Close, Float, Comment, Globe, Flag, Compare, Print,
    Number, Text, Boolean, Add, Copy, Chevron, Inspect
};

QIcon icon(Icon glyph);
void paintIcon(QPainter& painter, const QRectF& bounds, Icon glyph, const QColor& ink);

} // namespace flow::studio
