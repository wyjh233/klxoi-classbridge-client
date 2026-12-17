#include "ApplicationInstance.h"
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QWidget>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

ApplicationInstance::ApplicationInstance(QString role) : m_role(std::move(role)) {}

bool ApplicationInstance::maintenanceActive() const {
#ifdef Q_OS_WIN
    const auto name = QStringLiteral("Global\\KoalaTeaching-Maintenance-%1").arg(m_role);
    const auto handle = OpenMutexW(SYNCHRONIZE, FALSE, reinterpret_cast<LPCWSTR>(name.utf16()));
    if (handle) { CloseHandle(handle); return true; }
    return GetLastError() == ERROR_ACCESS_DENIED;
#else
    return false;
#endif
}

ApplicationInstance::Result ApplicationInstance::start(const QString& launchUrl) {
    if (maintenanceActive()) {
        m_error = QStringLiteral("正在安装、升级或卸载，请完成后再启动程序。");
        return Result::Error;
    }
    const auto root = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
        + QStringLiteral("/KoalaTeaching/instances");
    if (!QDir().mkpath(root)) {
        m_error = QStringLiteral("无法创建程序实例目录。");
        return Result::Error;
    }
    QString session;
#ifdef Q_OS_WIN
    DWORD sessionId = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId)) {
        m_error = QStringLiteral("无法获取 Windows 登录会话。");
        return Result::Error;
    }
    session = QString::number(sessionId);
#else
    session = qEnvironmentVariable("XDG_SESSION_ID") + qEnvironmentVariable("DISPLAY");
#endif
    const auto identity = QCryptographicHash::hash((root + session).toUtf8(), QCryptographicHash::Sha256).toHex().left(24);
    const auto name = QStringLiteral("classbridge-%1-%2").arg(m_role, QString::fromLatin1(identity));
    m_lock = std::make_unique<QLockFile>(QDir(root).filePath(name + QStringLiteral(".lock")));
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock()) {
        if (m_lock->error() != QLockFile::LockFailedError) {
            m_error = QStringLiteral("无法锁定程序实例目录。");
            return Result::Error;
        }
#ifdef Q_OS_WIN
        qint64 pid = 0;
        QString host, application;
        if (m_lock->getLockInfo(&pid, &host, &application))
            AllowSetForegroundWindow(static_cast<DWORD>(pid));
#endif
        QJsonObject payload{{"action", "activate"}};
        if (!launchUrl.trimmed().isEmpty()) {
            payload["url"] = launchUrl.trimmed();
        }
        const auto wire = QJsonDocument(payload).toJson(QJsonDocument::Compact) + '\n';

        QElapsedTimer deadline; deadline.start();
        QLocalSocket socket;
        do {
            socket.connectToServer(name);
            if (socket.waitForConnected(100)) {
                if (socket.write(wire) == wire.size() &&
                    (socket.bytesToWrite() == 0 || socket.waitForBytesWritten(1000)) &&
                    (socket.bytesAvailable() > 0 || socket.waitForReadyRead(5000)) &&
                    socket.readAll() == "OK")
                    return Result::Activated;
                break;
            }
            socket.abort();
            QThread::msleep(50);
        } while (deadline.elapsed() < 5000);
        m_error = QStringLiteral("程序已经运行，但暂时没有响应窗口唤回请求。请稍后重试。");
        return Result::Error;
    }
    if (maintenanceActive()) {
        m_error = QStringLiteral("正在安装、升级或卸载，请完成后再启动程序。");
        return Result::Error;
    }
    QLocalServer::removeServer(name);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (auto* socket = m_server.nextPendingConnection()) {
            socket->setReadBufferSize(4096);
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            QTimer::singleShot(3000, socket, &QLocalSocket::abort);
            auto buffer = std::make_shared<QByteArray>();
            auto handled = std::make_shared<bool>(false);
            const auto receive = [this, socket, buffer, handled] {
                if (*handled || !socket->bytesAvailable()) return;
                buffer->append(socket->readAll());
                if (buffer->size() > 4096) {
                    socket->abort();
                    return;
                }
                if (*buffer == "A") {
                    *handled = true;
                    if (m_activate) m_activate({});
                    socket->write("OK", 2);
                    socket->disconnectFromServer();
                    return;
                }
                const int nl = buffer->indexOf('\n');
                if (nl < 0) return;
                *handled = true;
                const auto doc = QJsonDocument::fromJson(buffer->left(nl));
                const auto obj = doc.object();
                if (obj.value("action").toString() == "activate") {
                    if (m_activate) m_activate(obj.value("url").toString());
                    socket->write("OK", 2);
                }
                socket->disconnectFromServer();
            };
            connect(socket, &QLocalSocket::readyRead, socket, receive);
            receive();
        }
    });
    if (!m_server.listen(name)) {
        m_error = QStringLiteral("无法启动程序窗口唤回通道：%1").arg(m_server.errorString());
        return Result::Error;
    }
    return Result::Primary;
}

void ApplicationInstance::showWindow(QWidget* window) {
    if (!window) return;
    window->setWindowState(window->windowState() & ~Qt::WindowMinimized);
    window->show(); window->raise(); window->activateWindow();
#ifdef Q_OS_WIN
    SetForegroundWindow(reinterpret_cast<HWND>(window->winId()));
#endif
}
