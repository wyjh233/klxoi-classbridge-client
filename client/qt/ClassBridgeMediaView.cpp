#include "ClassBridgeMediaView.h"
#include "ClassBridgeTransport.h"
#include "VeyonConfiguration.h"
#include "PlatformCoreFunctions.h"
#include "PlatformInputDeviceFunctions.h"
#include "KeyboardShortcutTrapper.h"
#include <QDir>
#include <QCoreApplication>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QKeyEvent>
#include <QInputMethodEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QMimeData>
#include <QBuffer>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QUuid>

ClassBridgeMediaView::ClassBridgeMediaView(QString source, QString stream, bool readOnly, bool owns, QWidget* parent)
    : QWidget(parent), m_source(std::move(source)), m_stream(std::move(stream)), m_readOnly(readOnly), m_ownsSubscription(owns) {
    setFocusPolicy(Qt::StrongFocus); setAttribute(Qt::WA_InputMethodEnabled, true); setMouseTracking(true); setMinimumSize(160, 100);
    setAccessibleName(QStringLiteral("公网课堂屏幕"));
    connect(&m_poll, &QTimer::timeout, this, [this] {
        const auto image = ClassBridgeTransport::streamFrame(m_stream);
        if (image.cacheKey() != m_image.cacheKey()) m_image = image;
        update();
        if (m_ownsSubscription && (m_quality != int(VeyonCore::config().remoteAccessImageQuality()) || (image.isNull() && QDateTime::currentMSecsSinceEpoch() - m_lastSubscribe > 2000))) subscribe();
        if (ClassBridgeTransport::session().value("course").toObject().isEmpty()) { releaseInputs(); if (m_ownsSubscription && window()) window()->close(); }
    });
    m_trapper = VeyonCore::platform().inputDeviceFunctions().createKeyboardShortcutTrapper(this);
    if (m_trapper) {
        m_trapper->setEnabled(false);
        connect(m_trapper, &KeyboardShortcutTrapper::shortcutTrapped, this, [this](KeyboardShortcutTrapper::Shortcut shortcut) {
            if (m_readOnly || !hasFocus()) return;
            if (shortcut == KeyboardShortcutTrapper::SuperKeyDown || shortcut == KeyboardShortcutTrapper::SuperKeyUp) {
                const bool pressed = shortcut == KeyboardShortcutTrapper::SuperKeyDown;
                ClassBridgeTransport::sendTypedInput(m_source, m_stream, 4, 0, 0, 0, pressed, 0, 0, Qt::Key_Meta, 0, 0, 0, {});
                if (pressed) m_keys.insert(Qt::Key_Meta); else m_keys.remove(Qt::Key_Meta);
                return;
            }
            int modifier = Qt::Key_Alt, key = 0;
            switch (shortcut) {
            case KeyboardShortcutTrapper::AltTab: key = Qt::Key_Tab; break;
            case KeyboardShortcutTrapper::AltEsc: key = Qt::Key_Escape; break;
            case KeyboardShortcutTrapper::AltSpace: key = Qt::Key_Space; break;
            case KeyboardShortcutTrapper::AltF4: key = Qt::Key_F4; break;
            case KeyboardShortcutTrapper::CtrlEsc: modifier = Qt::Key_Control; key = Qt::Key_Escape; break;
            default: break;
            }
            if (!key) return;
            if (!m_keys.contains(modifier)) sendShortcut({modifier, key});
            else {
                ClassBridgeTransport::sendTypedInput(m_source, m_stream, 4, 0, 0, 0, true, 0, 0, key, 0, 0, 0, {});
                ClassBridgeTransport::sendTypedInput(m_source, m_stream, 4, 0, 0, 0, false, 0, 0, key, 0, 0, 0, {});
            }
        });
    }
    m_poll.start(40);
    if (m_ownsSubscription) subscribe();
}
ClassBridgeMediaView::~ClassBridgeMediaView() {
    if (m_trapper) m_trapper->setEnabled(false);
    releaseInputs();
    if (m_ownsSubscription) ClassBridgeTransport::sendCommand({{"action", "media_unsubscribe"}, {"stream_id", m_stream}});
}
void ClassBridgeMediaView::subscribe() {
    m_lastSubscribe = QDateTime::currentMSecsSinceEpoch();
    m_quality = int(VeyonCore::config().remoteAccessImageQuality());
    ClassBridgeTransport::sendCommand({{"action", "media_subscribe"}, {"stream_id", m_stream}, {"source", m_source}, {"mode", "remote"},
        {"screen", m_screen}, {"quality", m_quality}, {"interval_ms", 50}, {"width_limit", 0}, {"readonly", m_readOnly}});
}
void ClassBridgeMediaView::setReadOnly(bool value) { releaseInputs(); m_readOnly = value; if (m_trapper) m_trapper->setEnabled(!value && hasFocus()); if (m_ownsSubscription) subscribe(); }
void ClassBridgeMediaView::setScreen(int value) { releaseInputs(); m_screen = value; m_image = {}; if (m_ownsSubscription) subscribe(); }
QImage ClassBridgeMediaView::image() const { return m_image; }
QRect ClassBridgeMediaView::imageRect() const {
    if (m_image.isNull()) return {};
    const auto size = m_image.size().scaled(this->size(), Qt::KeepAspectRatio);
    return {QPoint((width() - size.width()) / 2, (height() - size.height()) / 2), size};
}
QPoint ClassBridgeMediaView::imagePoint(QPoint point) const {
    const auto rect = imageRect();
    if (rect.isEmpty()) return {};
    return {qBound(0, (point.x() - rect.x()) * m_image.width() / rect.width(), m_image.width() - 1),
        qBound(0, (point.y() - rect.y()) * m_image.height() / rect.height(), m_image.height() - 1)};
}
void ClassBridgeMediaView::paintEvent(QPaintEvent*) {
    QPainter painter(this); painter.fillRect(rect(), Qt::black);
    if (m_image.isNull()) { painter.setPen(Qt::white); painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("正在同步屏幕…")); return; }
    painter.setRenderHint(QPainter::SmoothPixmapTransform); painter.drawImage(imageRect(), m_image);
    const auto cursor = ClassBridgeTransport::streamCursor(m_stream);
    if (cursor.value("visible").toBool()) {
        const auto target = imageRect();
        const QPointF point(target.x() + cursor.value("x").toDouble() * target.width() / m_image.width(), target.y() + cursor.value("y").toDouble() * target.height() / m_image.height());
        const auto shape = ClassBridgeTransport::streamCursorImage(m_stream);
        if (!shape.isNull()) {
            const double scale = cursor.value("scale").toDouble(1.0) * target.width() / m_image.width();
            painter.save(); painter.translate(point); painter.scale(scale, scale); painter.drawImage(QPoint(-cursor.value("hot_x").toInt(), -cursor.value("hot_y").toInt()), shape); painter.restore();
        }
        else { painter.setPen(Qt::black); painter.setBrush(Qt::white); painter.drawPolygon(QPolygonF{point, point + QPointF(0, 16), point + QPointF(4, 11), point + QPointF(10, 11)}); }
    }
}
bool ClassBridgeMediaView::sendInput(QJsonObject event) {
    if (m_readOnly) return false;
    event["action"] = "input"; event["target"] = m_source; event["stream_id"] = m_stream;
    return ClassBridgeTransport::sendCommand(event);
}
void ClassBridgeMediaView::mouseMoveEvent(QMouseEvent* event) {
    if (m_readOnly || !imageRect().contains(event->position().toPoint())) return;
    const auto point = imagePoint(event->position().toPoint());
    ClassBridgeTransport::sendTypedInput(m_source, m_stream, 1, point.x(), point.y(), 0, false, 0, 0, 0, 0, 0, 0, {});
}
void ClassBridgeMediaView::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (m_readOnly || !imageRect().contains(event->position().toPoint())) return;
    const auto point = imagePoint(event->position().toPoint());
    if (ClassBridgeTransport::sendTypedInput(m_source, m_stream, 2, point.x(), point.y(), int(event->button()), true, 0, 0, 0, 0, 0, 0, {}))
        m_buttons.insert(int(event->button()));
}
void ClassBridgeMediaView::mouseReleaseEvent(QMouseEvent* event) {
    if (!m_readOnly) {
        const auto point = imagePoint(event->position().toPoint());
        ClassBridgeTransport::sendTypedInput(m_source, m_stream, 2, point.x(), point.y(), int(event->button()), false, 0, 0, 0, 0, 0, 0, {});
    }
    m_buttons.remove(int(event->button()));
}
void ClassBridgeMediaView::wheelEvent(QWheelEvent* event) {
    if (!m_readOnly) {
        ClassBridgeTransport::sendTypedInput(m_source, m_stream, 3, 0, 0, 0, false, event->angleDelta().x(), event->angleDelta().y(), 0, 0, 0, 0, {});
    }
    event->accept();
}
void ClassBridgeMediaView::key(QKeyEvent* event, bool pressed) {
    if (m_readOnly || (event->isAutoRepeat() && !pressed)) return;
    if (ClassBridgeTransport::sendTypedInput(m_source, m_stream, 4, 0, 0, 0, pressed, 0, 0, event->key(), int(event->modifiers()), event->nativeVirtualKey(), event->nativeScanCode(), event->text())) {
        if (pressed) m_keys.insert(event->key()); else m_keys.remove(event->key());
    }
    event->accept();
}
void ClassBridgeMediaView::keyPressEvent(QKeyEvent* event) { key(event, true); }
void ClassBridgeMediaView::keyReleaseEvent(QKeyEvent* event) { key(event, false); }
void ClassBridgeMediaView::inputMethodEvent(QInputMethodEvent* event) {
    const auto text = event->commitString();
    if (!m_readOnly && !text.isEmpty() && text.size() <= 16384)
        ClassBridgeTransport::sendTypedInput(m_source, m_stream, 5, 0, 0, 0, false, 0, 0, 0, 0, 0, 0, text);
    event->accept();
}
QVariant ClassBridgeMediaView::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query == Qt::ImEnabled) return !m_readOnly;
    if (query == Qt::ImCursorRectangle) return QRect(imageRect().bottomLeft() - QPoint(0, 24), QSize(1, 24));
    if (query == Qt::ImSurroundingText || query == Qt::ImCurrentSelection) return QString();
    return QWidget::inputMethodQuery(query);
}
void ClassBridgeMediaView::releaseInputs() {
    if (!m_readOnly && (!m_keys.isEmpty() || !m_buttons.isEmpty()))
        ClassBridgeTransport::sendTypedInput(m_source, m_stream, 6, 0, 0, 0, false, 0, 0, 0, 0, 0, 0, {});
    m_keys.clear(); m_buttons.clear();
}
void ClassBridgeMediaView::focusInEvent(QFocusEvent* event) { if (m_trapper) m_trapper->setEnabled(!m_readOnly); QWidget::focusInEvent(event); }
void ClassBridgeMediaView::focusOutEvent(QFocusEvent* event) { if (m_trapper) m_trapper->setEnabled(false); releaseInputs(); QWidget::focusOutEvent(event); }
void ClassBridgeMediaView::closeEvent(QCloseEvent* event) { releaseInputs(); QWidget::closeEvent(event); }
void ClassBridgeMediaView::sendShortcut(const QList<int>& keys) {
    if (m_readOnly) return;
    for (int key : keys) ClassBridgeTransport::sendTypedInput(m_source, m_stream, 4, 0, 0, 0, true, 0, 0, key, 0, 0, 0, {});
    for (auto it = keys.crbegin(); it != keys.crend(); ++it) ClassBridgeTransport::sendTypedInput(m_source, m_stream, 4, 0, 0, 0, false, 0, 0, *it, 0, 0, 0, {});
}

void ClassBridgeTransport::openRemoteAccess(const ComputerControlInterface::Pointer& computer, bool viewOnly, QWidget* parent) {
    const auto source = memberId(computer);
    if (source.isEmpty()) return;
    auto* window = new QWidget(parent, Qt::Window); window->setAttribute(Qt::WA_DeleteOnClose);
    window->setWindowTitle(QStringLiteral("%1 · %2 · 考拉熊电子教室-老师端").arg(computer->computerName(), viewOnly ? QStringLiteral("屏幕查看") : QStringLiteral("远程控制")));
    window->setWindowIcon(brandIcon());
    auto* layout = new QVBoxLayout(window); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(0);
    auto* toolbar = new QToolBar(window); layout->addWidget(toolbar);
    auto* view = new ClassBridgeMediaView(source, QUuid::createUuid().toString(QUuid::Id128), viewOnly, true, window); layout->addWidget(view);
    auto* readOnly = toolbar->addAction(QStringLiteral("只读")); readOnly->setCheckable(true); readOnly->setChecked(viewOnly);
    QObject::connect(readOnly, &QAction::toggled, view, &ClassBridgeMediaView::setReadOnly);
    auto* screens = new QComboBox(toolbar); screens->setAccessibleName(QStringLiteral("选择显示器")); screens->addItem(QStringLiteral("全部显示器"), 0);
    for (int i = 1; i <= qMax(1, computer->screens().size()); ++i) screens->addItem(QStringLiteral("显示器 %1").arg(i), i);
    toolbar->addWidget(screens);
    auto* screenTimer = new QTimer(window); QObject::connect(screenTimer, &QTimer::timeout, window, [computer, screens] {
        const auto count = qMax(1, computer->screens().size()); if (screens->count() == count + 1) return;
        const auto selected = screens->currentData().toInt(); screens->blockSignals(true); screens->clear(); screens->addItem(QStringLiteral("全部显示器"), 0);
        for (int i = 0; i < count; ++i) screens->addItem(i < computer->screens().size() ? computer->screens()[i].name : QStringLiteral("显示器 %1").arg(i + 1), i + 1);
        screens->setCurrentIndex(qBound(0, selected, count)); screens->blockSignals(false);
    }); screenTimer->start(500);
    QObject::connect(screens, &QComboBox::currentIndexChanged, view, [view, screens] { view->setScreen(screens->currentData().toInt()); });
    toolbar->addAction(QStringLiteral("Ctrl+Esc"), view, [view] { view->sendShortcut({Qt::Key_Control, Qt::Key_Escape}); });
    toolbar->addAction(QStringLiteral("Alt+Tab"), view, [view] { view->sendShortcut({Qt::Key_Alt, Qt::Key_Tab}); });
    toolbar->addAction(QStringLiteral("截图"), view, [view, window] {
        const auto frame = view->image();
        if (frame.isNull()) {
            QMessageBox::information(window, QStringLiteral("保存屏幕截图"), QStringLiteral("当前尚未收到屏幕画面，请稍后再试。"));
            return;
        }
        const auto path = QFileDialog::getSaveFileName(window, QStringLiteral("保存屏幕截图"), QStringLiteral("课堂截图.png"), QStringLiteral("PNG 图片 (*.png)"));
        if (!path.isEmpty()) frame.save(path, "PNG");
    });
    toolbar->addAction(QStringLiteral("画面设置"), window, [window] { showDisplaySettings(window); });
    auto* full = toolbar->addAction(QStringLiteral("全屏")); full->setCheckable(true);
    QObject::connect(full, &QAction::toggled, window, [window](bool enabled) { if (enabled) window->showFullScreen(); else window->showNormal(); });
    toolbar->addAction(QStringLiteral("关闭"), window, &QWidget::close);
    QObject::connect(QApplication::clipboard(), &QClipboard::dataChanged, view, [source, view, readOnly] {
        if (!view->hasFocus() || readOnly->isChecked()) return;
        const auto clipboard = QApplication::clipboard();
        const auto* mime = clipboard->mimeData();
        const QImage img = (mime && mime->hasImage()) ? clipboard->image() : QImage{};
        const QString text = clipboard->text();
        if (ClassBridgeTransport::shouldSuppressClipboardEcho(text, img)) return;
        QByteArray image;
        if (!img.isNull()) { QBuffer output(&image); output.open(QIODevice::WriteOnly); img.save(&output, "PNG"); }
        if (image.size() > 16 * 1024 * 1024 || text.size() > 1024 * 1024) return;
        const QJsonObject command{{"action", "clipboard"}, {"target", source}, {"text", text}};
        if (image.isEmpty()) sendCommand(command); else sendBinary(command, image);
    });
    window->resize(1100, 720); window->show(); view->setFocus();
}
void ClassBridgeTransport::showDisplaySettings(QWidget* parent) {
    QDialog dialog(parent); dialog.setWindowTitle(QStringLiteral("考拉熊电子教室-老师端 · 画面设置")); dialog.setWindowIcon(brandIcon());
    auto* layout = new QVBoxLayout(&dialog); auto* form = new QFormLayout; layout->addLayout(form);
    QSettings settings(QSettings::UserScope, "KoalaTeaching", "KoalaTeachingSystem");
    int monitorQuality = 0, remoteQuality = 0, monitorInterval = 1000;
    loadDisplaySettings(monitorQuality, remoteQuality, monitorInterval);
    auto* monitor = new QComboBox(&dialog); auto* remote = new QComboBox(&dialog); auto* demo = new QComboBox(&dialog);
    const QStringList labels{QStringLiteral("最高（无损）"), QStringLiteral("高"), QStringLiteral("中"), QStringLiteral("低"), QStringLiteral("最低")};
    for (auto* combo : {monitor, remote, demo}) combo->addItems(labels);
    monitor->setCurrentIndex(monitorQuality);
    remote->setCurrentIndex(remoteQuality);
    demo->setCurrentIndex(qBound(0, settings.value("Demo/Quality", 0).toInt(), 4));
    auto* interval = new QSpinBox(&dialog); interval->setRange(40, 5000); interval->setSuffix(QStringLiteral(" ms")); interval->setValue(qBound(40, settings.value("Demo/Interval", 125).toInt(), 5000));
    auto* bandwidth = new QSpinBox(&dialog); bandwidth->setRange(0, 1000000); bandwidth->setSuffix(QStringLiteral(" Kbps")); bandwidth->setSpecialValueText(QStringLiteral("不限")); bandwidth->setValue(qBound(0, settings.value("Demo/BandwidthKbps", 0).toInt(), 1000000));
    form->addRow(QStringLiteral("监控画质"), monitor); form->addRow(QStringLiteral("远控画质"), remote); form->addRow(QStringLiteral("广播画质"), demo);
    form->addRow(QStringLiteral("广播更新间隔"), interval); form->addRow(QStringLiteral("广播带宽上限"), bandwidth);
    auto* feedback = new QLabel(QStringLiteral("静止画面不重复发送。保存后立即应用到已开启的公网画面。"), &dialog); feedback->setWordWrap(true); layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog); layout->addWidget(buttons);
    auto* administrator = buttons->addButton(QStringLiteral("打开管理员设置"), QDialogButtonBox::ActionRole);
    QObject::connect(administrator, &QPushButton::clicked, &dialog, [&] {
        const auto path = QDir(QCoreApplication::applicationDirPath()).filePath(
#ifdef Q_OS_WIN
            QStringLiteral("KoalaTeaching-Settings.exe")
#else
            QStringLiteral("veyon-configurator")
#endif
        );
        if (!VeyonCore::platform().coreFunctions().runProgramAsAdmin(path, {})) feedback->setText(QStringLiteral("无法打开管理员设置，请从开始菜单以管理员权限打开“考拉熊电子教室-老师端设置”。"));
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    settings.setValue("Display/MonitorQuality", monitor->currentIndex());
    settings.setValue("Display/RemoteQuality", remote->currentIndex());
    settings.setValue("Demo/Quality", demo->currentIndex());
    settings.setValue("Demo/Interval", interval->value());
    settings.setValue("Demo/BandwidthKbps", bandwidth->value());
    settings.sync();
    // 若当前具备系统注册表写权限，则顺带同步到底层 Veyon 配置；普通用户权限下跳过不报错。
    QSettings native(
#ifdef Q_OS_WIN
        QSettings::Registry64Format,
#else
        QSettings::NativeFormat,
#endif
        QSettings::SystemScope, "Veyon Solutions", "Veyon");
    native.setFallbacksEnabled(false);
    if (native.isWritable()) {
        native.setValue("Master/ComputerMonitoringImageQuality", monitor->currentIndex());
        native.setValue("Master/RemoteAccessImageQuality", remote->currentIndex());
        native.sync();
    }
    VeyonCore::config().setComputerMonitoringImageQuality(VncConnectionConfiguration::Quality(monitor->currentIndex()));
    VeyonCore::config().setRemoteAccessImageQuality(VncConnectionConfiguration::Quality(remote->currentIndex()));
    refreshMonitoring();
    sendCommand({{"action", "update_demo"}, {"quality", demo->currentIndex()}, {"interval_ms", interval->value()}, {"bandwidth_kbps", bandwidth->value()}});
}
