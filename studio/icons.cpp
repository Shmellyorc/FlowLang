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
            ink = QColor("#13c863");
        paintIcon(*painter, rect, glyph_, ink);
        painter->restore();
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap result(size);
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
    case Icon::Chevron:
        line({{9, 5}, {15, 12}, {9, 19}});
        break;
    }
    painter.restore();
}

} // namespace flow::studio
