#include "ScreenCodec.h"
#include <QApplication>
#include <QPainter>
#include <QDataStream>
#include <QElapsedTimer>
#include <iostream>
#include <stdexcept>
static void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
int main(int argc, char** argv) {
    QApplication application(argc, argv);
    try {
        QImage original(640, 480, QImage::Format_RGB32); original.fill(Qt::white);
        QPainter painter(&original); painter.setPen(Qt::black); painter.setFont(QFont("DejaVu Sans Mono", 12));
        for (int y = 0; y < 480; y += 20) painter.drawText(8, y + 16, QStringLiteral("第 %1 行  int value = %2; // classroom").arg(y / 20).arg(y)); painter.end();
        auto full = ScreenCodec::encode(original, {}, 0, true); QImage receiver;
        check(!full.bytes.isEmpty() && full.full, "首次画面不是完整帧");
        check(ScreenCodec::apply(full.bytes, receiver), "首次帧解码失败"); check(receiver == original, "无损完整帧像素不一致");
        auto unchanged = ScreenCodec::encode(original, original, 0, false); check(unchanged.bytes.isEmpty(), "静止画面重复发送");
        QImage edited = original; QPainter edit(&edited); edit.fillRect(220, 140, 80, 18, Qt::yellow); edit.end();
        auto update = ScreenCodec::encode(edited, original, 0, false); check(!update.full && update.changedTiles < 8, "局部编辑发送过多图块");
        check(ScreenCodec::apply(update.bytes, receiver) && receiver == edited, "局部更新重建错误");
        QImage scrolled = edited.copy(); QPainter scroll(&scrolled); scroll.drawImage(0, 0, edited.copy(0, 20, 640, 460)); scroll.fillRect(0, 460, 640, 20, Qt::white); scroll.end();
        auto shifted = ScreenCodec::encode(scrolled, edited, 0, false);
        QDataStream stream(shifted.bytes); stream.setByteOrder(QDataStream::LittleEndian); quint32 magic,w,h,count; quint8 fullFlag; stream >> magic >> w >> h >> fullFlag >> count;
        bool copied = false;
        for (quint32 i = 0; i < count; ++i) { quint8 kind; quint32 x,y,cw,ch; stream >> kind >> x >> y >> cw >> ch; if (kind == 1) { quint32 sx,sy; stream >> sx >> sy; copied = copied || qAbs(int(sy)-int(y)) == 20; } else { quint32 length; stream >> length; stream.skipRawData(int(length)); } }
        check(copied, "20px滚动未复用旧画面"); check(ScreenCodec::apply(shifted.bytes, receiver) && receiver == scrolled, "20px滚动重建错误");
        QImage undefinedAlpha(32, 32, QImage::Format_RGB32);
        for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) reinterpret_cast<QRgb*>(undefinedAlpha.scanLine(y))[x] = 0x0012ab34u;
        const auto opaque = ScreenCodec::encode(undefinedAlpha, {}, 0, true); QImage opaqueReceiver;
        check(ScreenCodec::apply(opaque.bytes, opaqueReceiver) && opaqueReceiver.pixel(16, 16) == qRgb(0x12, 0xab, 0x34), "DXGI alpha0 导致真实RGB丢失");
        auto lossy = ScreenCodec::encode(original, {}, 2, true); QImage lossyReceiver;
        check(ScreenCodec::apply(lossy.bytes, lossyReceiver), "有损帧解码失败");
        check(ScreenCodec::encode(original, original, 2, false).bytes.isEmpty(), "有损静止画面重复发送");
        auto corrupt = update.bytes; corrupt.chop(3); const auto baseline = receiver;
        check(!ScreenCodec::apply(corrupt, receiver) && receiver == baseline, "损坏更新修改了画布");
        QImage late; check(!ScreenCodec::apply(update.bytes, late), "增量应用到了缺少基准的接收端");
        check(ScreenCodec::apply(full.bytes, late) && ScreenCodec::apply(update.bytes, late) && ScreenCodec::apply(shifted.bytes, late) && late == scrolled, "中途加入快照及增量重放错误");
        std::cout << "PASS 无损全量/局部变化/20px滚动复用/DXGI无效alpha/有损静止/损坏包事务性/中途加入重放\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
