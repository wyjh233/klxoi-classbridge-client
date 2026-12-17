#include "PlatformCoreFunctions.h"
#include "PlatformPluginInterface.h"
#include "PlatformUserFunctions.h"
#include "PluginInterface.h"
#include "StandardInputReader.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPluginLoader>
#include <QProcess>
#include <QTimer>
#include <qt_windows.h>
#include <memory>

// 功能进程只从匿名管道读取一行鉴权令牌，不创建无法随 worker 退出的阻塞线程。
class ClassroomInputReader : public StandardInputReader {
public:
    explicit ClassroomInputReader(QObject* parent) : StandardInputReader(parent) {
        connect(&m_poll, &QTimer::timeout, this, &ClassroomInputReader::read);
        m_poll.start(10);
    }
private:
    void read() {
        const auto input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD available = 0;
        if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) {
            m_poll.stop();
            qCritical("考拉熊教学系统: 无法从标准输入管道读取功能进程鉴权令牌");
            return;
        }
        if (!available) return;
        char bytes[4096];
        DWORD count = 0;
        if (!ReadFile(input, bytes, qMin<DWORD>(available, sizeof(bytes)), &count, nullptr) || !count) {
            m_poll.stop();
            qCritical("考拉熊教学系统: 功能进程鉴权管道已关闭");
            return;
        }
        m_pending.append(bytes, int(count));
        const auto newline = m_pending.indexOf('\n');
        if (newline < 0) return;
        m_poll.stop();
        auto line = m_pending.left(newline);
        if (line.endsWith('\r')) line.chop(1);
        Q_EMIT lineRead(QString::fromUtf8(line));
    }
    QTimer m_poll;
    QByteArray m_pending;
};

// Veyon 的服务进程使用跨用户启动接口；ClassBridge 运行在登录用户的桌面会话中。
// 只为课堂会话改用普通子进程，保留会话环境和 stdin 鉴权，其余平台能力委托原插件。
class ClassroomCore : public PlatformCoreFunctions {
public:
    ClassroomCore(PlatformPluginInterface& native, QObject* owner) : m_native(native), m_owner(owner) {}
    bool applyConfiguration() override { return core().applyConfiguration(); }
    bool prepareSessionBusAccess() override { return core().prepareSessionBusAccess(); }
    void initNativeLoggingSystem(const QString& name) override { core().initNativeLoggingSystem(name); }
    void writeToNativeLoggingSystem(const QString& text, Logger::LogLevel level) override { core().writeToNativeLoggingSystem(text, level); }
    StandardInputReader* createStandardInputReader(QObject* parent) override { return new ClassroomInputReader(parent); }
    void reboot() override { core().reboot(); }
    void powerDown(bool updates) override { core().powerDown(updates); }
    void raiseWindow(QWidget* window, bool top) override { core().raiseWindow(window, top); }
    void disableScreenSaver() override { core().disableScreenSaver(); }
    void restoreScreenSaverSettings() override { core().restoreScreenSaverSettings(); }
    void setSystemUiState(bool enabled) override { core().setSystemUiState(enabled); }
    QString activeDesktopName() override { return core().activeDesktopName(); }
    bool isRunningAsAdmin() const override { return m_native.coreFunctions().isRunningAsAdmin(); }
    bool runProgramAsAdmin(const QString& path, const QStringList& args) override { return core().runProgramAsAdmin(path, args); }
    bool runProgramAsUser(const QString& path, const QStringList& args, const QString& user,
        const QString& desktop, const QByteArray& input) override {
        if (qEnvironmentVariableIsEmpty("VEYON_CLASSROOM_SESSION"))
            return core().runProgramAsUser(path, args, user, desktop, input);
        auto* process = new QProcess(m_owner);
        process->setProcessChannelMode(QProcess::ForwardedChannels);
        QObject::connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), process, &QObject::deleteLater);
        process->start(path, args);
        if (!process->waitForStarted(3000)) { delete process; return false; }
        process->write(input); process->closeWriteChannel();
        return true;
    }
    QString genericUrlHandler() const override { return m_native.coreFunctions().genericUrlHandler(); }
    QString queryDisplayDeviceName(const QScreen& screen) const override { return m_native.coreFunctions().queryDisplayDeviceName(screen); }
    QString getApplicationName(ProcessId pid) const override { return m_native.coreFunctions().getApplicationName(pid); }
private:
    PlatformCoreFunctions& core() { return m_native.coreFunctions(); }
    PlatformPluginInterface& m_native;
    QObject* m_owner;
};

class ClassBridgePlatform : public QObject, public PluginInterface, public PlatformPluginInterface {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "io.classbridge.Veyon.Plugins.Platform")
    Q_INTERFACES(PluginInterface PlatformPluginInterface)
public:
    ClassBridgePlatform() : m_loader(QDir(QCoreApplication::applicationDirPath()).filePath("plugins/windows-platform.dll")) {
        m_native = qobject_cast<PlatformPluginInterface*>(m_loader.instance());
        if (!m_native) qFatal("考拉熊教学系统: Windows 平台插件加载失败");
        m_core = std::make_unique<ClassroomCore>(*m_native, this);
        if (!qEnvironmentVariableIsEmpty("VEYON_CLASSROOM_SESSION") ||
            QFileInfo::exists(QDir(QCoreApplication::applicationDirPath()).filePath("classroom.json")))
            qputenv("VEYON_SESSION_ID", "0");
    }
    Plugin::Uid uid() const override { return QUuid("25f5e6bb-728c-4e6b-9a8c-3867d68549aa"); }
    QVersionNumber version() const override { return {1, 0}; }
    QString name() const override { return QStringLiteral("考拉熊电子教室 桌面会话平台"); }
    QString description() const override { return QStringLiteral("保留原生平台功能并在登录用户会话启动功能进程"); }
    QString vendor() const override { return QStringLiteral("考拉熊"); }
    QString copyright() const override { return QStringLiteral("考拉熊电子教室开发者"); }
    PlatformCoreFunctions& coreFunctions() override { return *m_core; }
    PlatformFilesystemFunctions& filesystemFunctions() override { return m_native->filesystemFunctions(); }
    PlatformInputDeviceFunctions& inputDeviceFunctions() override { return m_native->inputDeviceFunctions(); }
    PlatformNetworkFunctions& networkFunctions() override { return m_native->networkFunctions(); }
    PlatformServiceFunctions& serviceFunctions() override { return m_native->serviceFunctions(); }
    PlatformSessionFunctions& sessionFunctions() override { return m_native->sessionFunctions(); }
    PlatformUserFunctions& userFunctions() override { return m_native->userFunctions(); }
private:
    QPluginLoader m_loader;
    PlatformPluginInterface* m_native;
    std::unique_ptr<ClassroomCore> m_core;
};
#include "ClassBridgePlatform.moc"
