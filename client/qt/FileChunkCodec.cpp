#include "FileChunkCodec.h"
#include <QCoreApplication>
#include <QDir>
#include <QLibrary>
#include <QtEndian>

namespace {
using Uncompress = int (*)(unsigned char*, unsigned long*, const unsigned char*, unsigned long*);
Uncompress decoder() {
#ifdef Q_OS_WIN
    // 使用官方 Veyon 已携带的 zlib，避免引入交叉编译依赖或从工作目录加载 DLL。
    static QLibrary library(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("zlib1.dll")));
#else
    static QLibrary library(QStringLiteral("z"));
#endif
    static const auto function = reinterpret_cast<Uncompress>(library.resolve("uncompress2"));
    return function;
}
}

bool FileChunkCodec::available() { return decoder() != nullptr; }

std::optional<QByteArray> FileChunkCodec::compress(const QByteArray& data) {
    if (data.isEmpty() || data.size() > MaxChunkSize) return std::nullopt;
    auto packed = qCompress(data, 9);
    // 算上额外的格式标识；视频、图片和压缩包等不可压缩数据继续原样发送。
    if (packed.isEmpty() || packed.size() + 64 >= data.size()) return std::nullopt;
    return packed;
}

std::optional<QByteArray> FileChunkCodec::decompress(const QByteArray& data) {
    if (!available() || data.size() <= 4 || data.size() > MaxChunkSize) return std::nullopt;
    const auto expected = qFromBigEndian<quint32>(data.constData());
    if (!expected || expected > MaxChunkSize) return std::nullopt;
    // qUncompress 会按实际解压量扩大内存；这里固定输出上限并检查校验和和完整输入。
    QByteArray unpacked(expected, Qt::Uninitialized);
    auto outputSize = static_cast<unsigned long>(expected);
    auto inputSize = static_cast<unsigned long>(data.size() - 4);
    const auto status = decoder()(reinterpret_cast<unsigned char*>(unpacked.data()), &outputSize,
        reinterpret_cast<const unsigned char*>(data.constData() + 4), &inputSize);
    if (status != 0 || outputSize != expected || inputSize != static_cast<unsigned long>(data.size() - 4))
        return std::nullopt;
    return unpacked;
}
