#include "ClassroomSession.h"
#include "ClassBridgeMediaView.h"
#include "ClassBridgeTransport.h"
#include "ScreenCodec.h"
#include "DesktopCapture.h"
#include "FeatureManager.h"
#include "FeatureWorkerManager.h"
#include "VeyonServerInterface.h"
#include "VeyonConfiguration.h"
#include "LockWidget.h"
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QCursor>
#include <QUrl>
#include <cstring>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QImageReader>
#include <QMimeData>
#include <QPainter>
#include <QScreen>
#include <QSettings>
#include <QTcpServer>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <QUuid>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

class ClassroomFeatureExecutor : public VeyonServerInterface {
public:
    explicit ClassroomFeatureExecutor(RustClient& client) : VeyonServerInterface(nullptr), m_client(client), m_workers(*this, this) {}
    FeatureWorkerManager& featureWorkerManager() override { return m_workers; }
    int vncServerBasePort() const override { return VeyonCore::config().veyonServerPort(); }
    void setMinimumFramebufferUpdateInterval(const MessageContext&, int) override {}
    bool sendFeatureMessageReply(const MessageContext& context, const FeatureMessage& reply) override {
        auto* binding = context.connection();
        if (!binding) return false;
        QByteArray data; QBuffer output(&data); output.open(QIODevice::WriteOnly);
        return reply.sendPlain(&output) && m_client.sendBinary({{"action", "feature_reply"}, {"target", binding->property("source").toString()}, {"request_id", binding->property("request_id").toString()}}, data);
    }
    void execute(const QJsonObject& metadata, const QByteArray& bytes) {
        QBuffer input; input.setData(bytes); input.open(QIODevice::ReadOnly);
        FeatureMessage message;
        if (!message.isReadyForReceive(&input) || !message.receive(&input)) return;
        const auto key = metadata.value("source").toString() + ":" + message.featureUid().toString();
        auto* context = m_contexts.value(key);
        if (!context) {
            if (m_contexts.size() >= 4096) return;
            context = new QBuffer(this); context->setProperty("source", metadata.value("source").toString());
            context->open(QIODevice::ReadWrite); m_contexts.insert(key, context);
        }
        context->setProperty("request_id", metadata.value("request_id").toString());
        m_owners[message.featureUid()] = metadata.value("source").toString();
        VeyonCore::featureManager().handleFeatureMessage(*this, MessageContext(context, context), message);
        QJsonArray active; for (const auto& uid : VeyonCore::featureManager().activeFeatures(*this)) active.append(uid.toString());
        m_client.sendBinary({{"action", "feature_reply"}, {"target", metadata.value("source").toString()}, {"request_id", metadata.value("request_id").toString()}, {"active_features", active}}, {});
    }
    void releaseSource(const QString& source) {
        for (const auto& uid : {QUuid("ccb535a2-1d24-4cc1-a709-8b47d2b2ac79"), QUuid("e4a77879-e544-4fec-bc18-e534f33b934c")}) {
            if (m_owners.value(uid) == source) { m_workers.stopWorker(uid); m_owners.remove(uid); }
        }
    }
    void tick() {
        for (auto* binding : std::as_const(m_contexts)) VeyonCore::featureManager().sendAsyncFeatureMessages(*this, MessageContext(binding, binding));
    }
private:
    RustClient& m_client;
    FeatureWorkerManager m_workers;
    QMap<QString, QBuffer*> m_contexts;
    QMap<QUuid, QString> m_owners;
};

class CaptureStream {
public:
    QJsonObject options;
    QImage previous;
    QFutureWatcher<ScreenCodec::Encoded> encoder;
    QRect desktop;
    QSize canvas;
    quint64 epoch = 1, sequence = 0;
    qint64 next = 0, debtUntil = 0;
    bool full = true, busy = false;
    QString backend;
    QJsonArray screens;
    QPoint lastCursor{-100000, -100000};
    quintptr lastCursorShape = 0;
    QPoint cursorHotspot;
    bool lastCursorVisible = false;
};

namespace {
QByteArray cursorShape(QPoint& hotspot, quintptr& shape, bool& visible) {
#ifdef Q_OS_WIN
    CURSORINFO cursor{}; cursor.cbSize = sizeof(cursor);
    if (!GetCursorInfo(&cursor)) { visible = false; return {}; }
    visible = (cursor.flags & CURSOR_SHOWING) != 0; const auto current = quintptr(cursor.hCursor);
    if (shape == current) return {};
    shape = current; ICONINFO icon{};
    if (!GetIconInfo(cursor.hCursor, &icon)) return {};
    hotspot = QPoint(int(icon.xHotspot), int(icon.yHotspot));
    BITMAP bitmap{}; GetObject(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(bitmap), &bitmap);
    const int width = qBound(1, int(bitmap.bmWidth), 256), height = qBound(1, int(icon.hbmColor ? bitmap.bmHeight : bitmap.bmHeight / 2), 256);
    BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height; info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr; HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    HBITMAP imageBitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto original = SelectObject(dc, imageBitmap); memset(pixels, 0, size_t(width * height * 4));
    DrawIconEx(dc, 0, 0, cursor.hCursor, width, height, 0, nullptr, DI_NORMAL);
    QImage image(reinterpret_cast<uchar*>(pixels), width, height, QImage::Format_ARGB32); image = image.copy();
    bool alpha = false; for (int y = 0; y < height && !alpha; ++y) for (int x = 0; x < width; ++x) if (qAlpha(image.pixel(x, y))) { alpha = true; break; }
    if (!alpha && icon.hbmMask) {
        QImage mask(width, height, QImage::Format_RGB32); GetDIBits(screen, icon.hbmMask, 0, UINT(height), mask.bits(), &info, DIB_RGB_COLORS);
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) image.setPixel(x, y, (image.pixel(x, y) & 0xffffffu) | (qRed(mask.pixel(x, y)) ? 0u : 0xff000000u));
    }
    SelectObject(dc, original); DeleteObject(imageBitmap); DeleteDC(dc); ReleaseDC(nullptr, screen);
    if (icon.hbmColor) DeleteObject(icon.hbmColor); if (icon.hbmMask) DeleteObject(icon.hbmMask);
    QByteArray bytes; QBuffer output(&bytes); output.open(QIODevice::WriteOnly); image.save(&output, "PNG"); return bytes;
#else
    Q_UNUSED(hotspot) Q_UNUSED(shape) visible = true; return {};
#endif
}
QJsonArray screensMetadata() {
    QJsonArray screens;
    for (auto* screen : QGuiApplication::screens()) {
        const auto rect = screen->geometry(); screens.append(QJsonObject{{"name", screen->name()}, {"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()}, {"height", rect.height()}});
    }
    return screens;
}
}

ClassroomSession::ClassroomSession(RustClient& client, QObject* parent) : QObject(parent), m_client(client) {
    const auto state = m_client.snapshot();
    auto port = state.value("worker_port").toInt();
    if (port <= 0) { QTcpServer temporary; if (temporary.listen(QHostAddress::LocalHost, 0)) port = temporary.serverPort(); }
    if (port > 0) VeyonCore::config().setFeatureWorkerManagerPort(port);
    qputenv("VEYON_SESSION_ID", "0");
    const auto directory = state.value("session_dir").toString();
    if (!directory.isEmpty()) {
        const auto filePath = QDir(directory).filePath("session.json");
        QFile file(filePath); if (file.open(QIODevice::WriteOnly)) { auto initial = state; initial["worker_port"] = port; file.write(QJsonDocument(initial).toJson(QJsonDocument::Compact)); }
        qputenv("VEYON_CLASSROOM_SESSION", filePath.toUtf8());
        VeyonCore::config().setUserConfigurationDirectory(QDir(directory).filePath("config"));
    }
    connect(&m_poll, &QTimer::timeout, this, &ClassroomSession::poll); m_poll.start(20);
    connect(&m_capture, &QTimer::timeout, this, &ClassroomSession::capture); m_capture.start(20);
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
        if (m_settingClipboard) return;
        QSet<QString> viewers;
        for (const auto& stream : std::as_const(m_sources)) if (stream->options.value("mode") == "remote" && !stream->options.value("readonly").toBool()) viewers.insert(stream->options.value("viewer").toString());
        viewers.remove(QString());
        const auto clipboard = QApplication::clipboard();
        const auto* mime = clipboard->mimeData();
        const QImage img = (mime && mime->hasImage()) ? clipboard->image() : QImage{};
        const QString text = clipboard->text();
        if (ClassBridgeTransport::shouldSuppressClipboardEcho(text, img)) return;
        QByteArray image;
        if (!img.isNull()) { QBuffer output(&image); output.open(QIODevice::WriteOnly); img.save(&output, "PNG"); }
        if (image.size() > 16 * 1024 * 1024 || text.size() > 1024 * 1024) return;
        for (const auto& viewer : viewers) {
            const QJsonObject command{{"action", "clipboard"}, {"target", viewer}, {"text", text}};
            if (image.isEmpty()) m_client.command(command); else m_client.sendBinary(command, image);
        }
    });
    settings();
}
ClassroomSession::~ClassroomSession() { reset(); }
void ClassroomSession::reset() {
    m_input.releaseAll();
    for (const auto& stream : std::as_const(m_sources)) stream->encoder.waitForFinished();
    m_sources.clear(); m_canvases.clear(); m_executor.reset();
    delete m_window; m_window = nullptr; m_demoId.clear();
    ClassBridgeTransport::resetMedia(); ClassBridgeTransport::demoEnded();
}
bool ClassroomSession::teachingSource(const QString& source) const {
    for (const auto& item : m_client.snapshot().value("members").toArray()) {
        const auto member = item.toObject();
        if (member.value("id").toString() == source) return member.value("role").toString() == "teacher" || member.value("role").toString() == "assistant";
    }
    return false;
}
void ClassroomSession::poll() {
    const auto state = m_client.snapshot();
    const auto course = state.value("course").toObject().value("id").toString();
    if (m_course != course) { reset(); m_course = course; }
    if (!course.isEmpty() && !m_executor) m_executor = std::make_unique<ClassroomFeatureExecutor>(m_client);
    for (const auto& item : m_client.events()) event(item.toObject());
    RustClient::InputMessage inputMsg;
    for (int i = 0; i < 128 && m_client.nextInput(inputMsg); ++i) {
        if (!teachingSource(inputMsg.source)) {
            qWarning() << "考拉熊教学系统: input source is not an active teacher";
            continue;
        }
        const auto stream = m_sources.value(inputMsg.streamId);
        if (stream && stream->options.value("mode") == "remote" && !stream->options.value("readonly").toBool()) {
            m_input.apply(inputMsg, stream->desktop, stream->canvas);
        } else {
            qWarning() << "考拉熊教学系统: input stream is absent or read-only";
        }
    }
    RustClient::MediaMessage media;
    for (int i = 0; i < 64 && m_client.nextMedia(media); ++i) {
        if (media.kind == 1) {
            auto& canvas = m_canvases[media.streamId];
            if (!media.full && (canvas.epoch != media.epoch || media.sequence != canvas.sequence + 1)) {
                m_client.command({{"action", "request_snapshot"}, {"stream_id", media.streamId}});
                continue;
            }
            if (media.full) canvas.image = {};
            QString error;
            if (!ScreenCodec::apply(media.data, canvas.image, &error)) {
                m_client.command({{"action", "request_snapshot"}, {"stream_id", media.streamId}});
                continue;
            }
            canvas.epoch = media.epoch;
            canvas.sequence = media.sequence;
            ClassBridgeTransport::updateMemberScreens(media.source, media.screens, media.activeFeatures);
            ClassBridgeTransport::publishFrame(media.streamId, media.source, canvas.image);
        } else if (media.kind == 2) {
            ClassBridgeTransport::publishCursorFields(
                media.streamId,
                media.visible,
                media.x,
                media.y,
                media.hotX,
                media.hotY,
                media.scale,
                media.data);
        }
    }
    QJsonObject metadata; QByteArray bytes;
    for (int i = 0; i < 32 && m_client.nextBinary(metadata, bytes); ++i) event(metadata, bytes);
    if (m_executor) m_executor->tick();
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastSettings >= 1000) { settings(); m_lastSettings = now; ClassBridgeTransport::refreshMonitoring(); }
}
void ClassroomSession::event(const QJsonObject& metadata, const QByteArray& data) {
    const auto type = metadata.value("type").toString();
    const auto streamId = metadata.value("stream_id").toString();
    if (type == "capture_start") {
        if (streamId.isEmpty()) return;
        auto stream = m_sources.value(streamId);
        if (!stream) stream = std::make_shared<CaptureStream>();
        else { stream->encoder.waitForFinished(); ++stream->epoch; }
        stream->options = metadata; stream->previous = {}; stream->sequence = 0; stream->full = true; stream->busy = false; stream->next = 0;
        m_sources[streamId] = stream;
    } else if (type == "capture_stop") {
        bool wasWritableRemote = false;
        if (auto stream = m_sources.take(streamId)) {
            wasWritableRemote = stream->options.value("mode") == "remote" && !stream->options.value("readonly").toBool();
            stream->encoder.waitForFinished();
        }
        bool hasWritableRemote = false;
        for (const auto& stream : std::as_const(m_sources)) {
            if (stream->options.value("mode") == "remote" && !stream->options.value("readonly").toBool()) {
                hasWritableRemote = true;
                break;
            }
        }
        if (wasWritableRemote && !hasWritableRemote) {
            m_input.releaseAll();
        }
    } else if (type == "request_snapshot") {
        if (auto stream = m_sources.value(streamId)) stream->full = true;
    } else if (type == "media_reset") {
        m_canvases.remove(streamId);
        ClassBridgeTransport::invalidateStream(streamId);
    } else if (type == "frame") {
        auto& canvas = m_canvases[streamId];
        const auto epoch = quint64(metadata.value("epoch").toDouble()), sequence = quint64(metadata.value("sequence").toDouble());
        const bool full = metadata.value("full").toBool();
        if (!full && (canvas.epoch != epoch || sequence != canvas.sequence + 1)) {
            m_client.command({{"action", "request_snapshot"}, {"stream_id", streamId}}); return;
        }
        if (full) canvas.image = {};
        QString error;
        if (!ScreenCodec::apply(data, canvas.image, &error)) { m_client.command({{"action", "request_snapshot"}, {"stream_id", streamId}}); return; }
        canvas.epoch = epoch; canvas.sequence = sequence;
        ClassBridgeTransport::updateMemberState(metadata.value("source").toString(), metadata);
        ClassBridgeTransport::publishFrame(streamId, metadata.value("source").toString(), canvas.image);
    } else if (type == "cursor") {
        ClassBridgeTransport::publishCursor(streamId, metadata, data);
    } else if (type == "demo") {
        demo(metadata.value("state").toObject());
    } else if (type == "input") {
        if (!teachingSource(metadata.value("source").toString())) { qWarning() << "考拉熊教学系统: input source is not an active teacher"; return; }
        const auto stream = m_sources.value(streamId);
        if (stream && stream->options.value("mode") == "remote" && !stream->options.value("readonly").toBool()) {
            if (qEnvironmentVariableIsSet("KOALA_INPUT_DIAGNOSTICS")) qInfo() << "Teaching input" << metadata.value("event").toString() << stream->desktop << stream->canvas;
            RustClient::InputMessage msg;
            msg.source = metadata.value("source").toString();
            msg.streamId = streamId;
            msg.x = metadata.value("x").toInt();
            msg.y = metadata.value("y").toInt();
            msg.button = metadata.value("button").toInt();
            msg.pressed = metadata.value("pressed").toBool();
            msg.dx = metadata.value("dx").toInt();
            msg.dy = metadata.value("dy").toInt();
            msg.key = metadata.value("key").toInt();
            msg.modifiers = metadata.value("modifiers").toInt();
            msg.nativeVirtual = static_cast<unsigned int>(metadata.value("native_virtual").toInteger());
            msg.nativeScan = static_cast<unsigned int>(metadata.value("native_scan").toInteger());
            msg.text = metadata.value("text").toString();
            const auto ev = metadata.value("event").toString();
            if (ev == "move") msg.kind = RustClient::InputMove;
            else if (ev == "button") msg.kind = RustClient::InputButton;
            else if (ev == "wheel") msg.kind = RustClient::InputWheel;
            else if (ev == "key") msg.kind = RustClient::InputKey;
            else if (ev == "text") msg.kind = RustClient::InputText;
            else if (ev == "release_all") msg.kind = RustClient::InputReleaseAll;
            if (msg.kind != 0) m_input.apply(msg, stream->desktop, stream->canvas);
        } else qWarning() << "考拉熊教学系统: input stream is absent or read-only";
    } else if (type == "clipboard") {
        if (teachingSource(metadata.value("source").toString()) || m_client.snapshot().value("role") == "teacher") {
            const auto text = metadata.value("text").toString();
            if (text.size() > 1024 * 1024 || data.size() > 16 * 1024 * 1024) return;
            QImage image;
            if (!data.isEmpty()) {
                QBuffer input; input.setData(data); input.open(QIODevice::ReadOnly); QImageReader reader(&input, "PNG");
                const auto size = reader.size(); if (!size.isValid() || qint64(size.width()) * size.height() > 16 * 1024 * 1024) return;
                image = reader.read(); if (image.isNull()) return;
            }
            ClassBridgeTransport::noteRemoteClipboard(text, image);
            m_settingClipboard = true;
            auto* mime = new QMimeData; mime->setText(text); if (!image.isNull()) mime->setImageData(image); QApplication::clipboard()->setMimeData(mime);
            m_settingClipboard = false;
        }
    } else if (type == "feature") {
        if (m_executor && teachingSource(metadata.value("source").toString())) m_executor->execute(metadata, data);
    } else if (type == "feature_reply") {
        Q_EMIT featureReply(metadata, data);
        ClassBridgeTransport::updateMemberState(metadata.value("source").toString(), metadata);
        if (!data.isEmpty()) ClassBridgeTransport::dispatchFeatureReply(metadata.value("source").toString(), data);
    } else if (type == "open_browser") {
        const auto url = metadata.value("url").toString();
        if (!url.isEmpty()) QDesktopServices::openUrl(QUrl(url));
    } else if (type == "release_inputs" || type == "peer_left") { m_input.releaseAll(); if (type == "peer_left" && m_executor) m_executor->releaseSource(metadata.value("source").toString()); }
    else if (type == "session_ended" || type == "course_ended") { reset(); m_course.clear(); }
    else if (type == "course_changed") { const auto id = m_client.snapshot().value("course").toObject().value("id").toString(); if (id != m_course) { reset(); m_course = id; } }
}
void ClassroomSession::capture() {
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_sources.begin(); it != m_sources.end(); ++it) {
        const auto streamId = it.key(); const auto stream = it.value();
        if (stream->busy || now < stream->next || now < stream->debtUntil) continue;
        stream->next = now + qBound(30, stream->options.value("interval_ms").toInt(125), 5000);
        bool external = false; auto image = stream->options.value("mode") == "demo" ? ClassBridgeTransport::demoSourceFrame(external, stream->options.value("screen").toInt()) : QImage{};
        if (!external) {
            static DesktopCapture capture; image = capture.capture(stream->options.value("screen").toInt(), stream->desktop); stream->screens = capture.screens();
#ifdef Q_OS_WIN
            stream->backend = "dxgi";
#else
            stream->backend = "qscreen-x11";
#endif
        } else stream->backend = "native-lan";
        if (image.isNull()) continue;
        const auto widthLimit = stream->options.value("width_limit").toInt();
        if (widthLimit > 0 && image.width() > widthLimit) image = image.scaledToWidth(widthLimit, Qt::SmoothTransformation);
        image = image.convertToFormat(QImage::Format_RGB32); stream->canvas = image.size();
        bool visible = true;
        const auto shape = cursorShape(stream->cursorHotspot, stream->lastCursorShape, visible);
        const auto hotspot = stream->cursorHotspot;
#ifdef Q_OS_WIN
        POINT physicalCursor{}; GetPhysicalCursorPos(&physicalCursor);
        const QPoint cursor(physicalCursor.x, physicalCursor.y);
#else
        const auto cursor = QCursor::pos();
#endif
        const QPoint position((cursor.x() - stream->desktop.x()) * image.width() / qMax(1, stream->desktop.width()), (cursor.y() - stream->desktop.y()) * image.height() / qMax(1, stream->desktop.height()));
        visible = visible && stream->desktop.contains(cursor);
        if (position != stream->lastCursor || visible != stream->lastCursorVisible || !shape.isEmpty()) {
            const double scale = double(image.width()) / qMax(1, stream->desktop.width());
            m_client.sendCursor(streamId, visible, position.x(), position.y(), hotspot.x(), hotspot.y(), scale, shape);
            stream->lastCursor = position; stream->lastCursorVisible = visible;
        }
        if (!stream->full && image == stream->previous) continue;
        const bool full = stream->full; stream->full = false; stream->busy = true;
        const auto previous = stream->previous; const auto quality = stream->options.value("quality").toInt(0); const auto epoch = stream->epoch;
        const auto sourceImage = image;
        disconnect(&stream->encoder, nullptr, this, nullptr);
        connect(&stream->encoder, &QFutureWatcher<ScreenCodec::Encoded>::finished, this, [this, weak = std::weak_ptr<CaptureStream>(stream), streamId, sourceImage, epoch] {
            const auto stream = weak.lock(); if (!stream) return;
            stream->busy = false;
            if (m_sources.value(streamId) != stream || stream->epoch != epoch) return;
            const auto encoded = stream->encoder.result();
            if (encoded.bytes.isEmpty()) { stream->full = true; return; }
            const auto sequence = stream->sequence + 1;
            const QJsonArray screensForPacket = encoded.full
                ? (stream->screens.isEmpty() ? screensMetadata() : stream->screens)
                : QJsonArray{};
            if (m_client.sendFrame(streamId, epoch, sequence, encoded.full, screensForPacket, encoded.bytes)) {
                stream->sequence = sequence;
                stream->previous = sourceImage;
                const auto bandwidth = stream->options.value("bandwidth_kbps").toInt();
                if (bandwidth > 0) stream->debtUntil = QDateTime::currentMSecsSinceEpoch() + encoded.bytes.size() * 8 / bandwidth;
            } else stream->full = true;
        });
        stream->encoder.setFuture(QtConcurrent::run([image, previous, quality, full] { return ScreenCodec::encode(image, previous, quality, full); }));
    }
}
void ClassroomSession::demo(const QJsonObject& state) {
    ClassBridgeTransport::acceptDemoState(state);
    const auto id = state.value("id").toString();
    if (id == m_demoId) return;
    delete m_window; m_window = nullptr; m_demoId = id;
    if (id.isEmpty()) return;
    const auto snapshot = m_client.snapshot(); const auto own = snapshot.value("member_id").toString();
    const auto source = state.value("source").toString();
    if (source == own || (source.isEmpty() && snapshot.value("role") == "teacher")) return;
    const bool teacher = snapshot.value("role") == "teacher";
    if (!teacher && !state.value("targets").toArray().contains(own)) return;
    const bool fullscreen = !teacher && state.value("fullscreen").toBool();
    m_window = fullscreen ? new LockWidget(LockWidget::NoBackground) : new QWidget;
    m_window->setWindowTitle(QStringLiteral("考拉熊电子教室 · 屏幕演示"));
    m_window->setWindowIcon(ClassBridgeTransport::brandIcon());
    auto* layout = new QVBoxLayout(m_window); layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(new ClassBridgeMediaView(source, id, true, false, m_window));
    if (!fullscreen) { m_window->resize(1024, 640); m_window->show(); }
}
void ClassroomSession::settings() {
    int monitor = 0, remote = 0, monitorInterval = 1000;
    ClassBridgeTransport::loadDisplaySettings(monitor, remote, monitorInterval);
    VeyonCore::config().setComputerMonitoringImageQuality(VncConnectionConfiguration::Quality(monitor));
    VeyonCore::config().setRemoteAccessImageQuality(VncConnectionConfiguration::Quality(remote));
    VeyonCore::config().setComputerMonitoringUpdateInterval(monitorInterval);
}
