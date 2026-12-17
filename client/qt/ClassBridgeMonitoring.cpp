#include "ClassBridgeMonitoring.h"
#include <QGraphicsBlurEffect>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QPainter>

void ClassBridgeMonitoring::blur(QImage& image, qreal radius) {
    if (image.isNull()) return;
    // 使用稳定的公开接口，避免编译包和运行库之间的 Qt 私有符号差异。
    QGraphicsScene scene;
    auto pixmap = QPixmap::fromImage(image);
    pixmap.setDevicePixelRatio(1);
    auto* item = scene.addPixmap(pixmap);
    auto* effect = new QGraphicsBlurEffect;
    effect->setBlurRadius(radius);
    effect->setBlurHints(QGraphicsBlurEffect::QualityHint);
    item->setGraphicsEffect(effect);
    QImage result(image.size(), QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    scene.render(&painter, QRectF(image.rect()), QRectF(image.rect()), Qt::IgnoreAspectRatio);
    painter.end();
    result.setDevicePixelRatio(image.devicePixelRatio());
    image = result;
}
