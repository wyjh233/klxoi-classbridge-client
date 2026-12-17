#include "ScreenCodec.h"
#include <QDataStream>
#include <QIODevice>
#include <QHash>
#include <QPainter>
#include <webp/encode.h>
#include <webp/decode.h>
#include <cstring>
#include <vector>

namespace {
constexpr quint32 Magic = 0x4b544d31;
constexpr qsizetype MaxPacket = 64 * 1024 * 1024;
struct Operation { quint8 kind; QRect target; QPoint source; QByteArray bytes; };

// 64 位 FNV-1a 哈希：零堆分配替代 SHA-256，仅作候选匹配并辅以精确 memcmp。
quint64 fnv1aRect(const QImage& image, const QRect& rect) {
    quint64 h = 0xcbf29ce484222325ULL;
    constexpr quint64 prime = 0x100000001b3ULL;
    const int stride = rect.width() * 4;
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        const auto* p = image.constScanLine(y) + rect.left() * 4;
        for (int i = 0; i < stride; ++i) {
            h ^= quint64(p[i]);
            h *= prime;
        }
    }
    return h;
}

quint64 fnv1aRow(const uchar* p, int bytes) {
    quint64 h = 0xcbf29ce484222325ULL;
    constexpr quint64 prime = 0x100000001b3ULL;
    for (int i = 0; i < bytes; ++i) {
        h ^= quint64(p[i]);
        h *= prime;
    }
    return h;
}

bool same(const QImage& a, const QImage& b, const QRect& rect) {
    for (int y = rect.top(); y <= rect.bottom(); ++y)
        if (std::memcmp(a.constScanLine(y) + rect.left() * 4, b.constScanLine(y) + rect.left() * 4, size_t(rect.width()) * 4)) return false;
    return true;
}

bool sameRectOffset(const QImage& a, const QPoint& pa, const QImage& b, const QPoint& pb, QSize sz) {
    const size_t rowBytes = size_t(sz.width()) * 4;
    for (int dy = 0; dy < sz.height(); ++dy) {
        if (std::memcmp(
                a.constScanLine(pa.y() + dy) + pa.x() * 4,
                b.constScanLine(pb.y() + dy) + pb.x() * 4,
                rowBytes) != 0)
            return false;
    }
    return true;
}

QByteArray compress(const QImage& image, int quality) {
    WebPConfig config;
    if (!WebPConfigInit(&config)) return {};
    config.lossless = quality == 0;
    config.quality = quality == 0 ? 60 : (quality == 1 ? 90 : quality == 2 ? 75 : quality == 3 ? 55 : 35);
    config.method = 2;
    config.thread_level = 1;
    WebPPicture picture;
    if (!WebPPictureInit(&picture)) return {};
    picture.use_argb = 1; picture.width = image.width(); picture.height = image.height();
    WebPMemoryWriter writer; WebPMemoryWriterInit(&writer);
    picture.writer = WebPMemoryWrite; picture.custom_ptr = &writer;
    auto rgb = image.convertToFormat(QImage::Format_RGBA8888);
    // 桌面是完全不透明的；DXGI 等后端的保留 alpha 位不可令 WebP 丢弃真实 RGB。
    for (int y = 0; y < rgb.height(); ++y) for (int x = 0; x < rgb.width(); ++x) rgb.scanLine(y)[x * 4 + 3] = 255;
    const bool ok = WebPPictureImportRGBA(&picture, rgb.constBits(), rgb.bytesPerLine()) && WebPEncode(&config, &picture);
    QByteArray result;
    if (ok && writer.size <= size_t(MaxPacket)) result = QByteArray(reinterpret_cast<const char*>(writer.mem), qsizetype(writer.size));
    WebPPictureFree(&picture); WebPMemoryWriterClear(&writer);
    return result;
}

QImage decompress(const QByteArray& bytes, QSize expected) {
    int width = 0, height = 0;
    if (!WebPGetInfo(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()), &width, &height) || QSize(width, height) != expected) return {};
    QImage result(expected, QImage::Format_RGBA8888);
    if (!WebPDecodeRGBAInto(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()), result.bits(), size_t(result.sizeInBytes()), result.bytesPerLine())) return {};
    return result.convertToFormat(QImage::Format_RGB32);
}

void fail(QString* error, const QString& message) { if (error) *error = message; }

QList<QRect> mergeGridRects(const std::vector<bool>& dirty, int cols, int rows, int tileSize, int imgW, int imgH) {
    // 1. 每行合并连续脏块为水平区间；2. 与上一行 (x, width) 相同的垂直堆叠合并。
    QList<QRect> out;
    struct ActiveSpan { int x; int y; int w; int h; };
    QList<ActiveSpan> prevRow;
    for (int r = 0; r < rows; ++r) {
        const int y = r * tileSize;
        const int h = qMin(tileSize, imgH - y);
        QList<ActiveSpan> curRow;
        int c = 0;
        while (c < cols) {
            if (!dirty[size_t(r) * cols + c]) { ++c; continue; }
            const int startC = c;
            while (c < cols && dirty[size_t(r) * cols + c]) ++c;
            const int x = startC * tileSize;
            const int endX = qMin(c * tileSize, imgW);
            const int w = endX - x;
            bool merged = false;
            for (int i = 0; i < prevRow.size(); ++i) {
                if (prevRow[i].x == x && prevRow[i].w == w) {
                    prevRow[i].h += h;
                    curRow.append(prevRow[i]);
                    prevRow.removeAt(i);
                    merged = true;
                    break;
                }
            }
            if (!merged) {
                curRow.append({x, y, w, h});
            }
        }
        for (const auto& leftOver : std::as_const(prevRow)) {
            out.append({leftOver.x, leftOver.y, leftOver.w, leftOver.h});
        }
        prevRow = std::move(curRow);
    }
    for (const auto& leftOver : std::as_const(prevRow)) {
        out.append({leftOver.x, leftOver.y, leftOver.w, leftOver.h});
    }
    return out;
}
}

ScreenCodec::Encoded ScreenCodec::encode(const QImage& input, const QImage& old, int quality, bool full, QString* error) {
    Encoded result;
    if (input.isNull() || input.width() > MaxDimension || input.height() > MaxDimension || qint64(input.width()) * input.height() > 64 * 1024 * 1024) {
        fail(error, QStringLiteral("屏幕尺寸超出限制")); return result;
    }
    const auto image = input.convertToFormat(QImage::Format_RGB32);
    const auto previous = old.convertToFormat(QImage::Format_RGB32);
    full = full || previous.size() != image.size();
    result.full = full;
    int changedTiles = 0;
    if (!full) for (int y = 0; y < image.height(); y += TileSize) for (int x = 0; x < image.width(); x += TileSize)
        if (!same(image, previous, {x, y, qMin(TileSize, image.width() - x), qMin(TileSize, image.height() - y)})) ++changedTiles;
    if (!full && changedTiles == 0) return result;

    const bool detectMoves = !full && changedTiles >= 4;
    QHash<quint64, QList<QPoint>> oldTiles;
    if (detectMoves) {
        for (int y = 0; y + TileSize <= previous.height(); y += TileSize)
            for (int x = 0; x + TileSize <= previous.width(); x += TileSize) {
                const quint64 h = fnv1aRect(previous, {x, y, TileSize, TileSize});
                auto& bucket = oldTiles[h];
                if (bucket.size() < 8) bucket.append({x, y});
            }
    }
    QList<Operation> operations;
    QImage moved = previous;
    if (detectMoves) {
        moved = previous.copy();
        QPainter movement(&moved);
        // 按窄列找连续行的任意位移，零堆拷贝哈希索引 + 精确 memcmp 校验。
        for (int x = 0; x < image.width(); x += TileSize) {
            const int stripWidth = qMin(TileSize, image.width() - x);
            const int stripBytes = stripWidth * 4;
            QHash<quint64, QList<int>> rows;
            for (int y = 0; y < previous.height(); ++y) {
                const quint64 h = fnv1aRow(previous.constScanLine(y) + x * 4, stripBytes);
                auto& locations = rows[h];
                if (locations.size() < 64) locations.append(y);
            }
            for (int y = 0; y + 32 <= image.height();) {
                const uchar* curRow = image.constScanLine(y) + x * 4;
                if (std::memcmp(curRow, previous.constScanLine(y) + x * 4, size_t(stripBytes)) == 0) { ++y; continue; }
                const quint64 h = fnv1aRow(curRow, stripBytes);
                int bestSource = -1, bestLength = 0;
                for (int sourceY : rows.value(h)) {
                    if (sourceY == y || qAbs(sourceY - y) > 2048) continue;
                    int length = 0;
                    while (y + length < image.height() && sourceY + length < previous.height() &&
                        std::memcmp(image.constScanLine(y + length) + x * 4, previous.constScanLine(sourceY + length) + x * 4, size_t(stripBytes)) == 0) ++length;
                    if (length > bestLength) { bestLength = length; bestSource = sourceY; }
                }
                if (bestLength >= 32) {
                    const QRect target(x, y, stripWidth, bestLength);
                    operations.append({1, target, {x, bestSource}, {}});
                    movement.drawImage(target, previous, QRect(x, bestSource, stripWidth, bestLength));
                    y += bestLength;
                } else ++y;
            }
        }
    }

    const int cols = (image.width() + TileSize - 1) / TileSize;
    const int rows = (image.height() + TileSize - 1) / TileSize;
    std::vector<bool> dirty(size_t(cols) * rows, false);

    for (int r = 0; r < rows; ++r) {
        const int y = r * TileSize;
        for (int c = 0; c < cols; ++c) {
            const int x = c * TileSize;
            const QRect rect(x, y, qMin(TileSize, image.width() - x), qMin(TileSize, image.height() - y));
            if (!full && same(image, moved, rect)) continue;
            bool copied = false;
            if (!full && detectMoves && rect.size() == QSize(TileSize, TileSize)) {
                const quint64 h = fnv1aRect(image, rect);
                for (const QPoint& srcPt : oldTiles.value(h)) {
                    if (sameRectOffset(image, rect.topLeft(), previous, srcPt, rect.size())) {
                        operations.append({1, rect, srcPt, {}});
                        copied = true;
                        break;
                    }
                }
            }
            if (!copied) {
                dirty[size_t(r) * cols + c] = true;
            }
        }
    }

    const int boundedQuality = qBound(0, quality, 4);
    for (const QRect& region : mergeGridRects(dirty, cols, rows, TileSize, image.width(), image.height())) {
        auto bytes = compress(image.copy(region), boundedQuality);
        if (bytes.isEmpty()) { fail(error, QStringLiteral("屏幕 WebP 编码失败")); return {}; }
        operations.append({0, region, {}, std::move(bytes)});
    }

    if (operations.isEmpty()) return result;
    QByteArray packet;
    QDataStream stream(&packet, QIODevice::WriteOnly); stream.setByteOrder(QDataStream::LittleEndian);
    stream << Magic << quint32(image.width()) << quint32(image.height()) << quint8(full) << quint32(operations.size());
    for (const auto& operation : operations) {
        stream << operation.kind << quint32(operation.target.x()) << quint32(operation.target.y())
               << quint32(operation.target.width()) << quint32(operation.target.height());
        if (operation.kind == 1) stream << quint32(operation.source.x()) << quint32(operation.source.y());
        else { stream << quint32(operation.bytes.size()); stream.writeRawData(operation.bytes.constData(), int(operation.bytes.size())); }
    }
    if (stream.status() != QDataStream::Ok || packet.size() > MaxPacket) { fail(error, QStringLiteral("屏幕更新数据过大")); return {}; }
    result.changedTiles = operations.size(); result.bytes = std::move(packet);
    return result;
}

bool ScreenCodec::apply(const QByteArray& bytes, QImage& canvas, QString* error) {
    if (bytes.isEmpty() || bytes.size() > MaxPacket) { fail(error, QStringLiteral("屏幕更新长度无效")); return false; }
    QDataStream stream(bytes); stream.setByteOrder(QDataStream::LittleEndian);
    quint32 magic = 0, width = 0, height = 0, count = 0; quint8 full = 0;
    stream >> magic >> width >> height >> full >> count;
    if (magic != Magic || !width || !height || width > MaxDimension || height > MaxDimension || quint64(width) * height > 64 * 1024 * 1024 || full > 1 || count > 65536) {
        fail(error, QStringLiteral("屏幕更新头无效")); return false;
    }
    const QSize size{int(width), int(height)};
    if (!full && canvas.size() != size) { fail(error, QStringLiteral("需要重新同步完整画面")); return false; }
    QImage result = full ? QImage(size, QImage::Format_RGB32) : canvas.copy();
    if (full) result.fill(Qt::black);
    const auto old = canvas;
    QPainter painter(&result);
    for (quint32 i = 0; i < count; ++i) {
        quint8 kind = 0; quint32 x = 0, y = 0, w = 0, h = 0;
        stream >> kind >> x >> y >> w >> h;
        if (!w || !h || x >= width || y >= height || quint64(x) + w > width || quint64(y) + h > height) { fail(error, QStringLiteral("屏幕更新区域无效")); return false; }
        const QRect target{int(x), int(y), int(w), int(h)};
        if (kind == 1) {
            quint32 sx = 0, sy = 0; stream >> sx >> sy;
            if (full || old.isNull() || quint64(sx) + w > width || quint64(sy) + h > height) { fail(error, QStringLiteral("屏幕复制区域无效")); return false; }
            painter.drawImage(target, old, QRect(int(sx), int(sy), int(w), int(h)));
        } else if (kind == 0) {
            quint32 length = 0; stream >> length;
            if (!length || length > quint32(bytes.size()) || length > quint32(stream.device()->bytesAvailable())) { fail(error, QStringLiteral("屏幕图块长度无效")); return false; }
            QByteArray encoded(qsizetype(length), '\0');
            if (stream.readRawData(encoded.data(), int(length)) != int(length)) return false;
            const auto image = decompress(encoded, target.size());
            if (image.isNull()) { fail(error, QStringLiteral("屏幕 WebP 图块损坏")); return false; }
            painter.drawImage(target.topLeft(), image);
        } else { fail(error, QStringLiteral("未知屏幕更新操作")); return false; }
    }
    painter.end();
    if (stream.status() != QDataStream::Ok || !stream.atEnd()) { fail(error, QStringLiteral("屏幕更新数据不完整")); return false; }
    canvas = std::move(result); return true;
}
