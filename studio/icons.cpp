#include "studio/icons.h"

#include <QApplication>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>

#include <cmath>
#include <initializer_list>

namespace flow::studio {
namespace {

class StudioIcon final : public QIconEngine {
public:
    explicit StudioIcon(Icon glyph) : glyph_(glyph) {}
    QIconEngine* clone() const override { return new StudioIcon(glyph_); }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override
    {
        painter->save();
        if (mode == QIcon::Disabled)
            painter->setOpacity(0.38 * painter->opacity());
        QColor ink = QApplication::palette().color(
            mode == QIcon::Selected ? QPalette::HighlightedText : QPalette::WindowText);
        if (glyph_ == Icon::Run)
            ink = QApplication::palette().color(QPalette::Button).lightness() < 128
                ? QColor("#13c863") : QColor("#08743d");
        paintIcon(*painter, rect, glyph_, ink);
        painter->restore();
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap result(size);
        if (result.isNull())
            return result;
        result.fill(Qt::transparent);
        QPainter painter(&result);
        paint(&painter, QRect(QPoint(), size), mode, state);
        return result;
    }

private:
    Icon glyph_;
};

} // namespace

QIcon icon(Icon glyph)
{
    return QIcon(new StudioIcon(glyph));
}

void paintIcon(QPainter& painter, const QRectF& bounds, Icon glyph, const QColor& ink)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal side = qMin(bounds.width(), bounds.height());
    painter.translate(bounds.center() - QPointF(side / 2, side / 2));
    painter.scale(side / 24, side / 24);
    painter.setPen(QPen(ink, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    const auto line = [&](std::initializer_list<QPointF> points) {
        painter.drawPolyline(points.begin(), int(points.size()));
    };

    switch (glyph) {
    case Icon::Function:
        line({{13, 3}, {8, 3}, {7, 5}, {5, 18}, {3, 21}});
        line({{4, 9}, {11, 9}});
        line({{13, 12}, {21, 20}});
        line({{21, 12}, {13, 20}});
        break;
    case Icon::Convert:
        line({{3, 8}, {21, 8}, {17, 4}});
        line({{21, 16}, {3, 16}, {7, 20}});
        break;
    case Icon::Json:
        line({{9, 3}, {6, 3}, {6, 9}, {3, 12}, {6, 15}, {6, 21}, {9, 21}});
        line({{15, 3}, {18, 3}, {18, 9}, {21, 12}, {18, 15}, {18, 21}, {15, 21}});
        break;
    case Icon::Brand:
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#802cf0"));
        painter.drawRoundedRect(QRectF(1, 1, 22, 22), 5, 5);
        painter.setPen(QPen(Qt::white, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        line({{14, 5.5}, {8, 5.5}, {8, 13.5}, {13, 13.5}});
        line({{10, 9.5}, {16, 9.5}, {16, 18.5}, {10, 18.5}});
        break;
    case Icon::File:
        line({{6, 2.5}, {14, 2.5}, {18.5, 7}, {18.5, 21.5}, {6, 21.5}, {6, 2.5}});
        line({{14, 2.5}, {14, 7.5}, {18.5, 7.5}});
        line({{9, 12}, {15, 12}});
        line({{9, 15.5}, {15, 15.5}});
        break;
    case Icon::Folder:
        line({{2, 7}, {2, 4}, {9, 4}, {11, 7}, {21, 7}, {21, 19.5}, {2, 19.5}, {2, 7}, {17, 7}});
        break;
    case Icon::Save:
        line({{3.5, 3.5}, {17, 3.5}, {20.5, 7}, {20.5, 20.5}, {3.5, 20.5}, {3.5, 3.5}});
        line({{8, 3.5}, {8, 9}, {16, 9}, {16, 3.5}});
        line({{8, 20.5}, {8, 14}, {16, 14}, {16, 20.5}});
        break;
    case Icon::Undo:
    case Icon::Redo: {
        if (glyph == Icon::Redo) {
            painter.translate(24, 0);
            painter.scale(-1, 1);
        }
        line({{8, 5}, {3.5, 9}, {8, 13}});
        QPainterPath path(QPointF(4, 9));
        path.lineTo(14, 9);
        path.cubicTo(22, 9, 23, 19, 13, 19);
        painter.drawPath(path);
        break;
    }
    case Icon::Run:
        painter.setBrush(ink);
        line({{7, 3.5}, {21, 12}, {7, 20.5}, {7, 3.5}});
        painter.drawPolygon(QPolygonF{{7, 3.5}, {21, 12}, {7, 20.5}});
        break;
    case Icon::Pause:
        painter.setBrush(ink);
        painter.drawRoundedRect(QRectF(6, 4, 4, 16), 0.8, 0.8);
        painter.drawRoundedRect(QRectF(14, 4, 4, 16), 0.8, 0.8);
        break;
    case Icon::Stop:
        painter.setBrush(ink);
        painter.drawRoundedRect(QRectF(5, 5, 14, 14), 2, 2);
        break;
    case Icon::Build:
        painter.drawEllipse(QRectF(4.5, 4.5, 15, 15));
        painter.drawEllipse(QRectF(9, 9, 6, 6));
        line({{12, 1.5}, {12, 5}});
        line({{12, 19}, {12, 22.5}});
        line({{1.5, 12}, {5, 12}});
        line({{19, 12}, {22.5, 12}});
        break;
    case Icon::Publish:
        line({{5, 12}, {5, 20}, {19, 20}, {19, 12}});
        line({{12, 15}, {12, 4}});
        line({{8, 8}, {12, 4}, {16, 8}});
        break;
    case Icon::Settings: {
        QPolygonF outline;
        for (int point = 0; point < 32; ++point) {
            const qreal radians = (point - 1.5) * 0.19634954085;
            const qreal radius = point % 4 == 1 || point % 4 == 2 ? 10 : 8.1;
            outline << QPointF(12 + radius * std::cos(radians), 12 + radius * std::sin(radians));
        }
        painter.drawPolygon(outline);
        painter.drawEllipse(QRectF(8.6, 8.6, 6.8, 6.8));
        break;
    }
    case Icon::Panels:
        painter.drawRoundedRect(QRectF(2.5, 4, 19, 16), 2, 2);
        line({{9, 4}, {9, 20}});
        break;
    case Icon::Output:
    case Icon::Print:
        if (glyph == Icon::Output)
            painter.drawRoundedRect(QRectF(2.5, 4, 19, 16), 2, 2);
        line({{6, 8}, {10, 12}, {6, 16}});
        line({{12, 16}, {17.5, 16}});
        break;
    case Icon::Warning:
        line({{12, 3}, {22, 20}, {2, 20}, {12, 3}});
        line({{12, 9}, {12, 13}});
        painter.drawPoint(QPointF(12, 16.5));
        break;
    case Icon::Close:
        line({{6, 6}, {18, 18}});
        line({{18, 6}, {6, 18}});
        break;
    case Icon::Float:
        painter.drawRoundedRect(QRectF(4, 9, 11, 11), 1.5, 1.5);
        line({{9, 6}, {9, 4}, {20, 4}, {20, 15}, {18, 15}});
        break;
    case Icon::Comment:
        line({{3.5, 4.5}, {20.5, 4.5}, {20.5, 16}, {10, 16}, {5, 20}, {5, 16}, {3.5, 16}, {3.5, 4.5}});
        break;
    case Icon::Globe:
        painter.drawEllipse(QRectF(3, 3, 18, 18));
        painter.drawEllipse(QRectF(8, 3, 8, 18));
        line({{3, 12}, {21, 12}});
        break;
    case Icon::Flag:
        line({{4, 21}, {4, 3}});
        painter.setBrush(ink);
        painter.drawPolygon(QPolygonF{{4, 4}, {11, 3}, {15, 5}, {20, 4}, {20, 14}, {15, 15}, {11, 13}, {4, 14}});
        break;
    case Icon::Compare:
    case Icon::Boolean:
        line({{5, 12}, {10, 17}, {19, 7}});
        break;
    case Icon::Number:
        line({{10, 4}, {7, 20}});
        line({{17, 4}, {14, 20}});
        line({{5, 9}, {20, 9}});
        line({{4, 15}, {19, 15}});
        break;
    case Icon::Text:
        line({{4.5, 19}, {12, 4.5}, {19.5, 19}});
        line({{8, 13.5}, {16, 13.5}});
        break;
    case Icon::Add:
        line({{12, 5}, {12, 19}});
        line({{5, 12}, {19, 12}});
        break;
    case Icon::Copy:
        painter.drawRoundedRect(QRectF(4, 8, 11, 12), 1.5, 1.5);
        line({{9, 5}, {9, 3}, {20, 3}, {20, 16}, {18, 16}});
        break;
    case Icon::Inspect:
        painter.drawEllipse(QRectF(8, 8, 8, 11));
        line({{9, 9}, {6, 6}, {6, 4}});
        line({{15, 9}, {18, 6}, {18, 4}});
        line({{7, 11}, {4, 10}, {3, 8}});
        line({{17, 11}, {20, 10}, {21, 8}});
        line({{7, 14}, {3, 14}});
        line({{17, 14}, {21, 14}});
        line({{8, 17}, {5, 19}, {4, 21}});
        line({{16, 17}, {19, 19}, {20, 21}});
        break;
    case Icon::ChevronDown:
    case Icon::ChevronUp:
    case Icon::ChevronLeft:
    case Icon::Chevron:
        if (glyph != Icon::Chevron) {
            painter.translate(12, 12);
            painter.rotate(glyph == Icon::ChevronDown ? 90 : glyph == Icon::ChevronUp ? -90 : 180);
            painter.translate(-12, -12);
        }
        line({{9, 5}, {15, 12}, {9, 19}});
        break;
    case Icon::Info:
        painter.drawEllipse(QRectF(3, 3, 18, 18));
        line({{12, 11}, {12, 17}});
        painter.drawPoint(QPointF(12, 7.5));
        break;
    case Icon::Help: {
        painter.drawEllipse(QRectF(3, 3, 18, 18));
        QPainterPath question(QPointF(9, 9));
        question.cubicTo(9, 5.5, 16.5, 6, 15, 10);
        question.cubicTo(14, 12, 12, 11, 12, 14);
        painter.drawPath(question);
        painter.drawPoint(QPointF(12, 17));
        break;
    }
    case Icon::Pencil:
        line({{4, 20}, {5, 14}, {16, 3}, {21, 8}, {10, 19}, {4, 20}});
        line({{14, 5}, {19, 10}});
        break;
    case Icon::Eraser:
        line({{3, 13}, {12, 4}, {21, 13}, {14, 20}, {10, 20}, {3, 13}});
        line({{8, 8}, {17, 17}});
        break;
    case Icon::Dropper:
        line({{4, 20}, {6, 14}, {15, 5}, {19, 9}, {10, 18}, {4, 20}});
        line({{13, 3}, {21, 11}});
        break;
    case Icon::Hand:
        line({{7, 13}, {7, 6}, {10, 6}, {10, 12}, {10, 3}, {13, 3}, {13, 12},
            {13, 5}, {16, 5}, {16, 12}, {16, 7}, {19, 7}, {19, 16}, {16, 21}, {10, 21}, {5, 15}, {7, 13}});
        break;
    case Icon::Eye:
    case Icon::EyeOff: {
        QPainterPath path(QPointF(2, 12));
        path.quadTo(12, 0, 22, 12);
        path.quadTo(12, 24, 2, 12);
        painter.drawPath(path);
        painter.drawEllipse(QRectF(9, 9, 6, 6));
        if (glyph == Icon::EyeOff)
            line({{4, 4}, {20, 20}});
        break;
    }
    case Icon::Grid:
        painter.setPen(Qt::NoPen);
        painter.setBrush(ink);
        for (int y : {4, 10, 16})
            for (int x : {4, 10, 16})
                painter.drawRoundedRect(QRectF(x, y, 4, 4), 0.6, 0.6);
        break;
    case Icon::Select:
        line({{4, 9}, {4, 4}, {9, 4}});
        line({{15, 4}, {20, 4}, {20, 9}});
        line({{20, 15}, {20, 20}, {15, 20}});
        line({{9, 20}, {4, 20}, {4, 15}});
        break;
    case Icon::Rectangle:
        painter.drawRect(QRectF(4, 6, 16, 12));
        break;
    case Icon::Ellipse:
        painter.drawEllipse(QRectF(4, 6, 16, 12));
        break;
    case Icon::Line:
        line({{4, 20}, {20, 4}});
        break;
    case Icon::Fill:
        line({{3, 13}, {10, 6}, {17, 13}, {10, 20}, {3, 13}, {17, 13}});
        line({{7, 3}, {10, 6}});
        painter.drawPoint(QPointF(20, 17));
        break;
    case Icon::Move:
        line({{12, 3}, {12, 21}});
        line({{3, 12}, {21, 12}});
        line({{9, 6}, {12, 3}, {15, 6}});
        line({{9, 18}, {12, 21}, {15, 18}});
        line({{6, 9}, {3, 12}, {6, 15}});
        line({{18, 9}, {21, 12}, {18, 15}});
        break;
    case Icon::Previous:
    case Icon::Next:
        if (glyph == Icon::Previous) {
            painter.translate(24, 0);
            painter.scale(-1, 1);
        }
        line({{6, 5}, {16, 12}, {6, 19}, {6, 5}});
        line({{19, 5}, {19, 19}});
        break;
    case Icon::Fit:
        line({{4, 9}, {4, 4}, {9, 4}});
        line({{15, 4}, {20, 4}, {20, 9}});
        line({{20, 15}, {20, 20}, {15, 20}});
        line({{9, 20}, {4, 20}, {4, 15}});
        painter.drawRect(QRectF(9, 9, 6, 6));
        break;
    case Icon::Minimize:
        line({{5, 17}, {19, 17}});
        break;
    case Icon::Maximize:
        painter.drawRoundedRect(QRectF(5, 5, 14, 14), 1, 1);
        break;
    }
    painter.restore();
}

} // namespace flow::studio
