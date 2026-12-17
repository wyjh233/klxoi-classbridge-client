#include "ClassBridgeFileTransfer.h"
#include "ClassBridgeTransport.h"
#include "FileChunkCodec.h"
#include "FileTransferPlugin.h"
#include "VeyonWorkerInterface.h"

namespace {
using Argument = FileTransferPlugin::Argument;
constexpr int CodecArgument = 0x4342;
const QString Codec = QStringLiteral("qcompress-zlib-9");
const QString Raw = QStringLiteral("raw");

FeatureMessage encode(const FeatureMessage& message) {
    if (!message.hasArgument(Argument::DataChunk)) return FeatureMessage(message);
    FeatureMessage encoded(message);
    const auto data = message.argument(Argument::DataChunk).toByteArray();
    if (const auto packed = FileChunkCodec::compress(data))
        encoded.addArgument(Argument::DataChunk, *packed).addArgument(CodecArgument, Codec);
    else
        encoded.addArgument(CodecArgument, Raw);
    return FeatureMessage(encoded);
}
}

FeatureMessage ClassBridgeFileTransfer::encodeForComputer(const FeatureMessage& message, const ComputerControlInterface::Pointer& computer) {
    return ClassBridgeTransport::isClassroomComputer(computer) ? encode(message) : FeatureMessage(message);
}

void ClassBridgeFileTransfer::sendFeatureMessage(const FeatureMessage& message, const ComputerControlInterfaceList& computers) {
    std::optional<FeatureMessage> encoded;
    for (const auto& computer : computers) {
        if (!ClassBridgeTransport::isClassroomComputer(computer)) ClassBridgeTransport::sendComputerFeature(message, computer);
        else {
            // 同一文件块只压缩一次，供本批公网目标复用。
            if (!encoded) encoded = encodeForComputer(message, computer);
            ClassBridgeTransport::sendComputerFeature(*encoded, computer);
        }
    }
}

void ClassBridgeFileTransfer::sendToComputer(const ComputerControlInterface::Pointer& computer, const FeatureMessage& message) { sendFeatureMessage(message, {computer}); }

void ClassBridgeFileTransfer::sendFeatureMessageReply(VeyonWorkerInterface& worker, const FeatureMessage& reply) {
    worker.sendFeatureMessageReply(qEnvironmentVariableIsEmpty("VEYON_CLASSROOM_SESSION") ? reply : encode(reply));
}

bool ClassBridgeFileTransfer::decode(const FeatureMessage& incoming, FeatureMessage& decoded) {
    decoded = incoming;
    if (!incoming.hasArgument(Argument::DataChunk)) return true;
    const auto codec = incoming.argument(CodecArgument).toString();
    const auto chunk = incoming.argument(Argument::DataChunk).toByteArray();
    if (codec == Raw) return chunk.size() <= FileChunkCodec::MaxChunkSize;
    const auto unpacked = codec == Codec ? FileChunkCodec::decompress(chunk) : std::nullopt;
    if (!unpacked) {
        qWarning("ClassBridge: 拒绝未知格式、损坏或超出限制的文件块");
        return false;
    }
    decoded.addArgument(Argument::DataChunk, *unpacked);
    return true;
}
