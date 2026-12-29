#include "TrayIcons.hpp"

#include <QPainter>
#include <QPixmap>

QIcon makeTrayIcon(TrayIconKind iconKind) {
    constexpr int kIconSize = 64;
    QPixmap pixmap{kIconSize, kIconSize};
    pixmap.fill(Qt::transparent);
    QPainter painter{&pixmap};
    painter.setRenderHint(QPainter::Antialiasing);

    QColor fillColor;
    switch (iconKind) {
    case TrayIconKind::Disconnected: fillColor = QColor{128, 128, 128}; break;
    case TrayIconKind::Connected: fillColor = QColor{40, 170, 80}; break;
    case TrayIconKind::Muted: fillColor = QColor{230, 150, 30}; break;
    case TrayIconKind::Talking: fillColor = QColor{215, 40, 40}; break;
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(fillColor);
    painter.drawEllipse(QRectF{6, 6, kIconSize - 12.0, kIconSize - 12.0});

    // A white microphone body in the middle.
    painter.setBrush(Qt::white);
    painter.drawRoundedRect(QRectF{25, 14, 14, 24}, 7, 7);
    painter.setPen(QPen{Qt::white, 4, Qt::SolidLine, Qt::RoundCap});
    painter.setBrush(Qt::NoBrush);
    painter.drawArc(QRectF{19, 20, 26, 24}, 180 * 16, 180 * 16);
    painter.drawLine(QPointF{32, 44}, QPointF{32, 50});

    if (iconKind == TrayIconKind::Muted || iconKind == TrayIconKind::Disconnected) {
        painter.setPen(QPen{Qt::white, 5, Qt::SolidLine, Qt::RoundCap});
        painter.drawLine(QPointF{16, 16}, QPointF{48, 48});
    }
    painter.end();
    return QIcon{pixmap};
}
