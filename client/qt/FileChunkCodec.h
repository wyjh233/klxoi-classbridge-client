#pragma once
#include <QByteArray>
#include <optional>

namespace FileChunkCodec {
constexpr qsizetype MaxChunkSize = 256 * 1024;
bool available();
std::optional<QByteArray> compress(const QByteArray& data);
std::optional<QByteArray> decompress(const QByteArray& data);
}
