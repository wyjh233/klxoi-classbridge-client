#include "RustClient.h"
#include <QJsonDocument>

RustClient::RustClient(const QString& role, const QString& deployment) {
    const auto bytes = QJsonDocument(QJsonObject{{"role", role}, {"deployment_file", deployment}}).toJson(QJsonDocument::Compact);
    parse(classroom_new(bytes.constData(), &m_client));
}
RustClient::~RustClient() { classroom_free(m_client); }
QJsonObject RustClient::parse(char* response) const {
    const auto object = QJsonDocument::fromJson(QByteArray(response)).object();
    classroom_string_free(response);
    if (!object.value("ok").toBool()) m_error = object.value("error").toString();
    return object;
}
QJsonObject RustClient::snapshot() const {
    return m_client ? parse(classroom_snapshot(m_client)).value("value").toObject() : QJsonObject{};
}
bool RustClient::command(const QJsonObject& command) {
    if (!m_client) return false;
    const auto bytes = QJsonDocument(command).toJson(QJsonDocument::Compact);
    return parse(classroom_command(m_client, bytes.constData())).value("ok").toBool();
}

QJsonArray RustClient::events() {
    return m_client ? parse(classroom_events(m_client)).value("value").toArray() : QJsonArray{};
}

bool RustClient::sendBinary(const QJsonObject& command, const QByteArray& data) {
    if (!m_client) return false;
    const auto metadata = QJsonDocument(command).toJson(QJsonDocument::Compact);
    return parse(classroom_send_binary(m_client, metadata.constData(), reinterpret_cast<const unsigned char*>(data.constData()), size_t(data.size()))).value("ok").toBool();
}
bool RustClient::nextBinary(QJsonObject& event, QByteArray& data) {
    if (!m_client) return false;
    unsigned char* bytes = nullptr; size_t length = 0;
    const auto response = parse(classroom_binary_next(m_client, &bytes, &length));
    if (bytes) { data = QByteArray(reinterpret_cast<const char*>(bytes), qsizetype(length)); classroom_bytes_free(bytes, length); }
    else data.clear();
    const auto value = response.value("value");
    if (!response.value("ok").toBool() || value.isNull() || value.isUndefined()) return false;
    event = value.toObject(); return true;
}

bool RustClient::sendInput(const QString& target, const QString& streamId, const InputMessage& input) {
    if (!m_client) return false;
    const auto tgt = target.toUtf8();
    const auto sid = streamId.toUtf8();
    const auto txt = input.text.toUtf8();
    return classroom_send_input(
        m_client,
        tgt.constData(),
        sid.constData(),
        input.kind,
        input.x,
        input.y,
        input.button,
        input.pressed ? 1 : 0,
        input.dx,
        input.dy,
        input.key,
        input.modifiers,
        input.nativeVirtual,
        input.nativeScan,
        txt.isEmpty() ? nullptr : txt.constData()) == 1;
}

bool RustClient::nextInput(InputMessage& out) {
    if (!m_client) return false;
    CInputEvent raw{};
    if (classroom_next_input(m_client, &raw) != 1) return false;
    out.kind = raw.kind;
    out.x = raw.x;
    out.y = raw.y;
    out.button = raw.button;
    out.pressed = raw.pressed != 0;
    out.dx = raw.dx;
    out.dy = raw.dy;
    out.key = raw.key;
    out.modifiers = raw.modifiers;
    out.nativeVirtual = raw.native_virtual;
    out.nativeScan = raw.native_scan;
    out.source = raw.source ? QString::fromUtf8(raw.source) : QString();
    out.streamId = raw.stream_id ? QString::fromUtf8(raw.stream_id) : QString();
    out.text = raw.text ? QString::fromUtf8(raw.text) : QString();
    classroom_input_free(&raw);
    return true;
}

bool RustClient::sendCursor(const QString& streamId, bool visible, int x, int y, int hotX, int hotY, double scale, const QByteArray& shape) {
    if (!m_client) return false;
    const auto sid = streamId.toUtf8();
    return classroom_send_cursor(
        m_client,
        sid.constData(),
        visible ? 1 : 0,
        x,
        y,
        hotX,
        hotY,
        scale,
        reinterpret_cast<const unsigned char*>(shape.constData()),
        size_t(shape.size())) == 1;
}

bool RustClient::sendFrame(const QString& streamId, quint64 epoch, quint64 sequence, bool full, const QJsonArray& screens, const QByteArray& data) {
    if (!m_client) return false;
    const auto sid = streamId.toUtf8();
    QByteArray screensBytes;
    if (!screens.isEmpty()) {
        screensBytes = QJsonDocument(screens).toJson(QJsonDocument::Compact);
    }
    return classroom_send_frame(
        m_client,
        sid.constData(),
        epoch,
        sequence,
        full ? 1 : 0,
        screensBytes.isEmpty() ? nullptr : screensBytes.constData(),
        reinterpret_cast<const unsigned char*>(data.constData()),
        size_t(data.size())) == 1;
}

bool RustClient::nextMedia(MediaMessage& out) {
    if (!m_client) return false;
    CMediaEvent raw{};
    if (classroom_next_media(m_client, &raw) != 1) return false;
    out.kind = raw.kind;
    out.full = raw.full != 0;
    out.visible = raw.visible != 0;
    out.epoch = raw.epoch;
    out.sequence = raw.sequence;
    out.x = raw.x;
    out.y = raw.y;
    out.hotX = raw.hot_x;
    out.hotY = raw.hot_y;
    out.scale = raw.scale;
    out.streamId = raw.stream_id ? QString::fromUtf8(raw.stream_id) : QString();
    out.source = raw.source ? QString::fromUtf8(raw.source) : QString();
    out.screens = (raw.screens_json && raw.screens_json[0])
        ? QJsonDocument::fromJson(QByteArray(raw.screens_json)).array()
        : QJsonArray{};
    out.activeFeatures = (raw.active_features_json && raw.active_features_json[0])
        ? QJsonDocument::fromJson(QByteArray(raw.active_features_json)).array()
        : QJsonArray{};
    if (raw.data && raw.length > 0) {
        out.data = QByteArray(reinterpret_cast<const char*>(raw.data), qsizetype(raw.length));
    } else {
        out.data.clear();
    }
    classroom_media_free(&raw);
    return true;
}
