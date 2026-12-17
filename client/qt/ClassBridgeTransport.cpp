#include "ClassBridgeTransport.h"
#include "AuthenticationProxy.h"
#include "FeatureManager.h"
#include "NetworkObjectDirectory.h"
#include "NetworkObjectDirectoryManager.h"
#include "VeyonConfiguration.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QImageReader>
#include <QMessageBox>
#include <QHash>
#include <QUuid>
#include <QSettings>
#include <QDateTime>
static void initBrandResources() { Q_INIT_RESOURCE(brand); }
namespace {
std::function<bool(const QJsonObject&)> sender;
std::function<QJsonObject()> snapshot;
ClassBridgeTransport::BinarySender binarySender;
ClassBridgeTransport::InputSender inputSender;
struct PublicComputer {
    ComputerControlInterface::Pointer computer;
    QString stream;
    QSize size;
    int quality = -1;
    int intervalMs = -1;
    qint64 subscribed = 0;
    qint64 cachedFrameKey = 0;
    QSize cachedScaledSize;
    QImage cachedScaledImage;
};
QHash<QString, PublicComputer> computers;
QHash<QString, QImage> frames;
QHash<QString, QJsonObject> cursors;
QHash<QString, QImage> cursorImages;
QHash<QString, QString> latestStreams;
QString requestedDemoId;
bool relayDemo = false;
ComputerControlInterface::Pointer demoSource;
ComputerControlInterface::UpdateMode demoSourceMode;
QByteArray lastRemoteClipboardHash;
qint64 lastRemoteClipboardAt = 0;
QByteArray clipboardFingerprint(const QString& text, const QImage& image) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto utf8 = text.toUtf8();
    hash.addData(utf8.constData(), utf8.size());
    hash.addData("\0IMG:", 5);
    if (!image.isNull()) {
        const auto normalized = image.convertToFormat(QImage::Format_ARGB32);
        const int dims[2]{normalized.width(), normalized.height()};
        hash.addData(reinterpret_cast<const char*>(dims), sizeof(dims));
        for (int y = 0; y < normalized.height(); ++y) {
            hash.addData(reinterpret_cast<const char*>(normalized.constScanLine(y)), qsizetype(normalized.width()) * 4);
        }
    }
    return hash.result();
}
const QSet<QUuid> demoIds{
    QUuid("6f4cd922-b63e-40bf-9451-536065c7cdf9"), QUuid("07b375e1-8ab6-4b48-bcb7-75fb3d56035b"),
    QUuid("68c55fb9-127e-4c9f-9c90-28b998bf1a47"), QUuid("b4e542e2-1deb-48ac-910a-bbf8ac9a0bde"),
    QUuid("ebfc5ec4-f725-4bfc-a93a-c6d4864c6806"), QUuid("7b6231bd-eb89-45d3-af32-f70663b2f878"),
    QUuid("ae45c3db-dc2e-4204-ae8b-374cdab8c62c"), QUuid("e4b6e743-1f5b-491d-9364-e091086200f4")
};
QJsonObject member(const QString& id) {
    if (!snapshot) return {};
    for (const auto& entry : snapshot().value("members").toArray())
        if (entry.toObject().value("id").toString() == id) return entry.toObject();
    return {};
}
class ConnectionAuthentication : public AuthenticationProxy {
public:
    ConnectionAuthentication(const AuthenticationCredentials& credentials, RfbVeyonAuth::Type type) : m_type(type) { setCredentials(credentials); }
    RfbVeyonAuth::Type initCredentials() override { return authenticationTypes().contains(m_type) ? m_type : RfbVeyonAuth::Invalid; }
private: RfbVeyonAuth::Type m_type;
};
}
QIcon ClassBridgeTransport::brandIcon() {
    initBrandResources();
    QIcon icon;
    for (int size : {16, 24, 32, 48, 64, 128, 256}) {
        icon.addFile(QStringLiteral(":/koala/logo-%1.png").arg(size), QSize(size, size));
    }
    return icon;
}
void ClassBridgeTransport::setSender(std::function<bool(const QJsonObject&)> send, std::function<QJsonObject()> state) {
    if (!send) { demoEnded(); resetMedia(); }
    sender = std::move(send); snapshot = std::move(state);
}
void ClassBridgeTransport::setBinarySender(BinarySender send) { binarySender = std::move(send); }
void ClassBridgeTransport::setInputSender(InputSender send) { inputSender = std::move(send); }
bool ClassBridgeTransport::sendCommand(const QJsonObject& command) { return sender && sender(command); }
bool ClassBridgeTransport::sendBinary(const QJsonObject& command, const QByteArray& bytes) { return binarySender && binarySender(command, bytes); }
bool ClassBridgeTransport::sendTypedInput(const QString& target, const QString& streamId, unsigned int kind, int x, int y, int button, bool pressed, int dx, int dy, int key, int modifiers, unsigned int nativeVirtual, unsigned int nativeScan, const QString& text) {
    return inputSender && inputSender(target, streamId, kind, x, y, button, pressed, dx, dy, key, modifiers, nativeVirtual, nativeScan, text);
}
QJsonObject ClassBridgeTransport::session() { return snapshot ? snapshot() : QJsonObject{}; }
bool ClassBridgeTransport::enabled() { return bool(sender); }
bool ClassBridgeTransport::initializeAuthentication() {
    if (!sender) return VeyonCore::instance()->initAuthentication();
    auto* directory = VeyonCore::networkObjectDirectoryManager().configuredDirectory();
    const auto hosts = directory->queryObjects(NetworkObject::Type::Host, NetworkObject::Attribute::None, {});
    bool hasNative = false;
    for (const auto& host : hosts) if (!host.hostAddress().startsWith("koala:")) hasNative = true;
    if (hasNative && !VeyonCore::instance()->initAuthentication())
        QMessageBox::warning(nullptr, QStringLiteral("局域网认证"), QStringLiteral("局域网认证未完成，请在配置器中检查认证设置。OJ 公网课堂仍可登录。"));
    return true;
}
int ClassBridgeTransport::localServerPort() { return VeyonCore::config().veyonServerPort() + VeyonCore::sessionId(); }
QString ClassBridgeTransport::memberId(const ComputerControlInterface::Pointer& computer) {
    if (!computer || !computer->computer().hostName().startsWith("koala:")) return {};
    return computer->computer().hostName().mid(6);
}
bool ClassBridgeTransport::isClassroomComputer(const ComputerControlInterface::Pointer& computer) { return !memberId(computer).isEmpty(); }
ComputerControlInterface::State ClassBridgeTransport::state(const ComputerControlInterface::Pointer& computer) {
    if (!isClassroomComputer(computer)) return computer->state();
    const auto entry = member(memberId(computer));
    return !entry.isEmpty() && entry.value("online").toBool(true) ? ComputerControlInterface::State::Connected : ComputerControlInterface::State::Disconnected;
}
QImage ClassBridgeTransport::framebuffer(const ComputerControlInterface::Pointer& computer, bool scaled) {
    const auto id = memberId(computer);
    if (id.isEmpty()) return scaled ? computer->scaledFramebuffer() : computer->framebuffer();
    auto registered = computers.find(id);
    const auto streamKey = registered == computers.end() ? latestStreams.value(id) : registered->stream;
    auto image = frames.value(streamKey);
    const auto targetSize = computer->scaledFramebufferSize();
    if (scaled && !image.isNull() && targetSize.isValid()) {
        if (registered != computers.end()
            && registered->cachedFrameKey == image.cacheKey()
            && registered->cachedScaledSize == targetSize
            && !registered->cachedScaledImage.isNull()) {
            return registered->cachedScaledImage;
        }
        auto resized = image.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (registered != computers.end()) {
            registered->cachedFrameKey = image.cacheKey();
            registered->cachedScaledSize = targetSize;
            registered->cachedScaledImage = resized;
        }
        return resized;
    }
    return image;
}
QSize ClassBridgeTransport::screenSize(const ComputerControlInterface::Pointer& computer) {
    return isClassroomComputer(computer) ? framebuffer(computer).size() : computer->screenSize();
}
bool ClassBridgeTransport::queueEmpty(const ComputerControlInterface::Pointer& computer) {
    return isClassroomComputer(computer) ? session().value("file_queue_bytes").toDouble() < 1024 * 1024 : computer->isMessageQueueEmpty();
}
void ClassBridgeTransport::startConnection(ComputerControlInterface* computer, QSize size, ComputerControlInterface::UpdateMode mode, bool localSession) {
    const auto pointer = computer->weakPointer();
    const auto id = memberId(pointer);
    if (!id.isEmpty()) {
        auto& item = computers[id];
        if (item.computer.data() != computer) QObject::connect(computer, &QObject::destroyed, [id, computer] {
            if (computers.value(id).computer.data() == computer) { const auto stream = computers.take(id).stream; ClassBridgeTransport::sendCommand({{"action", "media_unsubscribe"}, {"stream_id", stream}}); }
        });
        item.computer = pointer;
        if (item.size != size) item.quality = -1; item.size = size; computer->setScaledFramebufferSize(size);
        const auto entry = member(id); computer->setUserInformation(entry.value("name").toString(), entry.value("nickname").toString());
        if (item.stream.isEmpty()) item.stream = QUuid::createUuid().toString(QUuid::Id128);
        const auto quality = int(VeyonCore::config().computerMonitoringImageQuality());
        const auto intervalMs = qBound(100, VeyonCore::config().computerMonitoringUpdateInterval(), 10000);
        if (item.quality != quality || item.intervalMs != intervalMs || (frames.value(item.stream).isNull() && QDateTime::currentMSecsSinceEpoch() - item.subscribed > 2000)) {
            item.quality = quality; item.intervalMs = intervalMs; item.subscribed = QDateTime::currentMSecsSinceEpoch();
            sendCommand({{"action", "media_subscribe"}, {"source", id}, {"stream_id", item.stream}, {"mode", "monitor"},
                {"screen", 0}, {"quality", quality}, {"width_limit", qMax(160, size.width())}, {"interval_ms", intervalMs}, {"readonly", true}});
        }
        return;
    }
    Q_UNUSED(localSession)
    if (mode == ComputerControlInterface::UpdateMode::Disabled && enabled()) return;
    const auto credentials = VeyonCore::authenticationCredentials();
    const auto type = VeyonCore::config().authenticationMethod() == VeyonCore::AuthenticationMethod::KeyFileAuthentication ? RfbVeyonAuth::KeyFile : RfbVeyonAuth::Logon;
    computer->start(size, mode, new ConnectionAuthentication(credentials, type));
}
void ClassBridgeTransport::invalidateStream(const QString& stream) {
    frames.remove(stream); cursors.remove(stream); cursorImages.remove(stream);
    // 订阅重配也会重置画布；先等待新首帧，不能立即重订阅形成 reset 循环。
}
void ClassBridgeTransport::refreshMonitoring() {
    for (auto it = computers.begin(); it != computers.end();) {
        if (member(it.key()).isEmpty()) { sendCommand({{"action", "media_unsubscribe"}, {"stream_id", it->stream}}); it = computers.erase(it); }
        else { auto* pointer = it->computer.data(); auto size = it->size; ++it; startConnection(pointer, size, ComputerControlInterface::UpdateMode::Monitoring); }
    }
}
void ClassBridgeTransport::sendComputerFeature(const FeatureMessage& message, const ComputerControlInterface::Pointer& computer) { sendFeatureMessage(message, {computer}); }
void ClassBridgeTransport::sendFeatureMessage(const FeatureMessage& message, const ComputerControlInterfaceList& targets) {
    QJsonArray ids;
    for (const auto& computer : targets) {
        const auto id = memberId(computer);
        if (id.isEmpty()) computer->sendFeatureMessage(message);
        else { computers[id].computer = computer; ids.append(id); }
    }
    if (ids.isEmpty()) return;
    QByteArray data; QBuffer buffer(&data); buffer.open(QIODevice::WriteOnly);
    if (message.sendPlain(&buffer)) sendBinary({{"action", "feature"}, {"targets", ids}, {"request_id", session().value("member_id").toString() + ":" + message.featureUid().toString(QUuid::WithoutBraces)}}, data);
}
void ClassBridgeTransport::dispatchFeatureReply(const QString& id, const QByteArray& data) {
    const auto computer = computers.value(id).computer;
    if (!computer) return;
    QBuffer input; input.setData(data); input.open(QIODevice::ReadOnly);
    FeatureMessage message;
    if (message.isReadyForReceive(&input) && message.receive(&input)) VeyonCore::featureManager().handleFeatureMessage(computer, message);
}
void ClassBridgeTransport::updateMemberState(const QString& id, const QJsonObject& metadata) {
    updateMemberScreens(
        id,
        metadata.contains("screens") ? metadata.value("screens").toArray() : QJsonArray{},
        metadata.contains("active_features") ? metadata.value("active_features").toArray() : QJsonArray{});
}
void ClassBridgeTransport::updateMemberScreens(const QString& id, const QJsonArray& rawScreens, const QJsonArray& rawActiveFeatures) {
    const auto computer = computers.value(id).computer; if (!computer) return;
    if (!rawActiveFeatures.isEmpty()) {
        FeatureUidList features; for (const auto& value : rawActiveFeatures) features.append(QUuid(value.toString())); computer->setActiveFeatures(features);
    }
    if (!rawScreens.isEmpty()) {
        ComputerControlInterface::ScreenList screens; int index = 0;
        for (const auto& value : rawScreens) { const auto item = value.toObject(); screens.append({index++, item.value("name").toString(), QRect(item.value("x").toInt(), item.value("y").toInt(), item.value("width").toInt(), item.value("height").toInt())}); }
        computer->setScreens(screens);
    }
}
void ClassBridgeTransport::publishFrame(const QString& stream, const QString& source, const QImage& image) {
    frames[stream] = image;
    if (!source.isEmpty()) {
        latestStreams[source] = stream;
        const auto computer = computers.value(source).computer;
        if (computer && computers.value(source).stream == stream) { Q_EMIT computer->framebufferUpdated(); Q_EMIT computer->stateChanged(); }
    }
}
QImage ClassBridgeTransport::streamFrame(const QString& stream) { return frames.value(stream); }
void ClassBridgeTransport::publishCursor(const QString& stream, const QJsonObject& cursor, const QByteArray& image) {
    publishCursorFields(
        stream,
        cursor.value("visible").toBool(),
        cursor.value("x").toInt(),
        cursor.value("y").toInt(),
        cursor.value("hot_x").toInt(),
        cursor.value("hot_y").toInt(),
        cursor.value("scale").toDouble(1.0),
        image);
}
void ClassBridgeTransport::publishCursorFields(const QString& stream, bool visible, int x, int y, int hotX, int hotY, double scale, const QByteArray& image) {
    cursors[stream] = QJsonObject{
        {"visible", visible}, {"x", x}, {"y", y}, {"hot_x", hotX}, {"hot_y", hotY}, {"scale", scale}
    };
    if (!image.isEmpty()) {
        if (image.size() > 1024 * 1024) return;
        QBuffer input; input.setData(image); input.open(QIODevice::ReadOnly);
        QImageReader reader(&input, "PNG"); const auto size = reader.size();
        if (!size.isValid() || size.width() > 256 || size.height() > 256) return;
        const auto decoded = reader.read();
        if (!decoded.isNull()) cursorImages[stream] = decoded;
    }
}
QJsonObject ClassBridgeTransport::streamCursor(const QString& stream) { return cursors.value(stream); }
QImage ClassBridgeTransport::streamCursorImage(const QString& stream) { return cursorImages.value(stream); }
void ClassBridgeTransport::resetMedia() { frames.clear(); cursors.clear(); cursorImages.clear(); latestStreams.clear(); computers.clear(); }
bool ClassBridgeTransport::handlesDemo(Feature::Uid uid) { return sender && demoIds.contains(uid); }
bool ClassBridgeTransport::startDemo(VeyonMasterInterface& master, const Feature& feature, ComputerControlInterfaceList& targets, int screen) {
    if (!handlesDemo(feature.uid())) return false;
    const auto name = feature.name();
    if (!name.startsWith("ShareOwnScreen") && !name.startsWith("ShareUserScreen")) return false;
    QJsonArray ids; ComputerControlInterfaceList native;
    for (const auto& target : targets) { const auto id = memberId(target); if (id.isEmpty()) native.append(target); else ids.append(id); }
    if (ids.isEmpty()) return false;
    QJsonValue source = QJsonValue::Null;
    if (name.startsWith("ShareUserScreen")) {
        const auto selected = master.selectedComputerControlInterfaces();
        if (selected.size() != 1 || state(selected.first()) != ComputerControlInterface::State::Connected) return true;
        const auto id = memberId(selected.first());
        if (!id.isEmpty()) source = id;
        else { demoSource = selected.first(); demoSourceMode = demoSource->updateMode(); demoSource->setUpdateMode(ComputerControlInterface::UpdateMode::Live); }
    }
    if (relayDemo) sendCommand({{"action", "stop_demo"}});
    requestedDemoId = QUuid::createUuid().toString(QUuid::Id128); relayDemo = true;
    sendCommand({{"action", "start_demo"}, {"demo_id", requestedDemoId}, {"source", source}, {"targets", ids},
        {"fullscreen", !name.endsWith("Window")}, {"screen", screen},
        {"quality", QSettings(QSettings::UserScope, "KoalaTeaching", "KoalaTeachingSystem").value("Demo/Quality", 0).toInt()},
        {"interval_ms", QSettings(QSettings::UserScope, "KoalaTeaching", "KoalaTeachingSystem").value("Demo/Interval", 125).toInt()},
        {"bandwidth_kbps", QSettings(QSettings::UserScope, "KoalaTeaching", "KoalaTeachingSystem").value("Demo/BandwidthKbps", 0).toInt()}});
    targets = native; return targets.isEmpty();
}
bool ClassBridgeTransport::stopDemo(const Feature& feature, ComputerControlInterfaceList& targets) {
    if (!handlesDemo(feature.uid())) return false;
    if (relayDemo) sendCommand({{"action", "stop_demo"}}); demoEnded();
    ComputerControlInterfaceList native;
    for (const auto& target : targets) if (!isClassroomComputer(target)) native.append(target);
    targets = native; return targets.isEmpty();
}
bool ClassBridgeTransport::demoActive(Feature::Uid uid) { return demoIds.contains(uid) && relayDemo; }
QImage ClassBridgeTransport::demoSourceFrame(bool& external, int screen) { Q_UNUSED(screen) external = bool(demoSource); return demoSource ? demoSource->framebuffer() : QImage{}; }
void ClassBridgeTransport::publishDemoFrame(const QImage&) {}
bool ClassBridgeTransport::acceptDemoState(const QJsonObject& state) { requestedDemoId = state.value("id").toString(); relayDemo = !requestedDemoId.isEmpty(); return true; }
bool ClassBridgeTransport::isCurrentDemo(const QString& id) { return id == requestedDemoId; }
void ClassBridgeTransport::demoEnded() { requestedDemoId.clear(); relayDemo = false; if (demoSource) { demoSource->setUpdateMode(demoSourceMode); demoSource.clear(); } }
void ClassBridgeTransport::loadDisplaySettings(int& monitorQuality, int& remoteQuality, int& monitorIntervalMs) {
    QSettings native(
#ifdef Q_OS_WIN
        QSettings::Registry64Format,
#else
        QSettings::NativeFormat,
#endif
        QSettings::SystemScope, "Veyon Solutions", "Veyon");
    native.setFallbacksEnabled(false);
    native.sync();
    monitorQuality = qBound(0, native.value("Master/ComputerMonitoringImageQuality", 0).toInt(), 4);
    remoteQuality = qBound(0, native.value("Master/RemoteAccessImageQuality", 0).toInt(), 4);
    monitorIntervalMs = qBound(100, native.value("Master/ComputerMonitoringUpdateInterval", 1000).toInt(), 10000);

    QSettings user(QSettings::UserScope, "KoalaTeaching", "KoalaTeachingSystem");
    if (user.contains("Display/MonitorQuality")) {
        monitorQuality = qBound(0, user.value("Display/MonitorQuality", monitorQuality).toInt(), 4);
    }
    if (user.contains("Display/RemoteQuality")) {
        remoteQuality = qBound(0, user.value("Display/RemoteQuality", remoteQuality).toInt(), 4);
    }
}
void ClassBridgeTransport::noteRemoteClipboard(const QString& text, const QImage& image) {
    lastRemoteClipboardHash = clipboardFingerprint(text, image);
    lastRemoteClipboardAt = QDateTime::currentMSecsSinceEpoch();
}
bool ClassBridgeTransport::shouldSuppressClipboardEcho(const QString& text, const QImage& image) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (lastRemoteClipboardHash.isEmpty() || now - lastRemoteClipboardAt > 2000) {
        return false;
    }
    return clipboardFingerprint(text, image) == lastRemoteClipboardHash;
}
