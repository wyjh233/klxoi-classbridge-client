#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>

// 每批更新先从旧画布执行复制，再覆盖变化块；不依赖有损视频参考帧。
class ScreenCodec {
public:
    static constexpr int TileSize = 128;
    static constexpr int MaxDimension = 16384;
    struct Encoded {
        QByteArray bytes;
        bool full = false;
        int changedTiles = 0;
    };
    static Encoded encode(const QImage& image, const QImage& previous, int quality, bool full, QString* error = nullptr);
    static bool apply(const QByteArray& bytes, QImage& canvas, QString* error = nullptr);
};
