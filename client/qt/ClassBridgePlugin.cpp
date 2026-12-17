#include "ClassBridgePlugin.h"
#include "RoomDialog.h"
#include "ClassroomSession.h"
#include "ClassBridgeTransport.h"
#include "ClassBridgeDirectory.h"
#include "ApplicationInstance.h"
#include "LaunchUrl.h"
#include "FeatureManager.h"
#include "VeyonServerInterface.h"
#include <QBuffer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtEndian>
#include "NetworkObjectDirectory.h"
#include "NetworkObjectDirectoryManager.h"
#include "VeyonConfiguration.h"
#include "VeyonMasterInterface.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QTimer>
#include <QTranslator>
#include <cstdlib>

namespace {
const QUuid RoomAction(QStringLiteral("dd558a3c-05a3-469e-8416-a6e3c6680f40"));
const QUuid LanAuthenticationAction(QStringLiteral("5966901a-e59e-441c-8f1d-6ec23e20f33e"));
}

ClassBridgePlugin::ClassBridgePlugin(QObject* parent) : QObject(parent) {
    if (!VeyonCore::instance()) return;
    const auto component = VeyonCore::component();
    if (component == VeyonCore::Component::Server || component == VeyonCore::Component::Worker) {
        const auto path = qEnvironmentVariable("VEYON_CLASSROOM_SESSION");
        if (!path.isEmpty()) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) qFatal("考拉熊教学系统: 无法读取功能会话配置");
            applySession(QJsonDocument::fromJson(file.readAll()).object());
        }
        return;
    }
    if (component != VeyonCore::Component::Master) return;

    const QString initialLaunchUrl = findLaunchUrlInArgs(QCoreApplication::arguments(), true);
    m_instance = std::make_unique<ApplicationInstance>(QStringLiteral("teacher"));
    const auto result = m_instance->start(initialLaunchUrl);
    // 此时仍在官方 Veyon 的初始化阶段，尚未创建课堂和进入事件循环。
    if (result == ApplicationInstance::Result::Activated) std::exit(EXIT_SUCCESS);
    if (result == ApplicationInstance::Result::Error) {
        QMessageBox::critical(nullptr, QStringLiteral("课堂启动失败"), m_instance->error());
        std::exit(EXIT_FAILURE);
    }
    m_instance->setActivationHandler([this](const QString& url) {
        auto* master = VeyonCore::instance()->findChild<VeyonMasterInterface*>();
        if (master) ApplicationInstance::showWindow(master->mainWindow());
        if (!url.trimmed().isEmpty() && m_client && m_client->valid()) {
            if (!m_dialog) m_dialog = new RoomDialog(*m_client, true, master ? master->mainWindow() : nullptr);
            m_dialog->handleLaunchUrl(url);
        }
    });

    const auto path = qEnvironmentVariable("VEYON_CLASSROOM_CONFIG",
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("classroom.json")));
    // 未安装课堂服务器配置时，普通 Veyon 仍能正常启动，用户可通过课堂按钮看到原因。
    m_client = std::make_unique<RustClient>(QStringLiteral("teacher"), path);
    if (m_client->valid()) {
        ClassBridgeTransport::setSender(
            [this](const QJsonObject& command) { return m_client->command(command); },
            [this] { return m_client->snapshot(); });
        ClassBridgeTransport::setBinarySender(
            [this](const QJsonObject& command, const QByteArray& data) { return m_client->sendBinary(command, data); });
        ClassBridgeTransport::setInputSender(
            [this](const QString& target, const QString& streamId, unsigned int kind, int x, int y, int button, bool pressed, int dx, int dy, int key, int modifiers, unsigned int nv, unsigned int ns, const QString& text) {
                RustClient::InputMessage msg;
                msg.kind = kind;
                msg.x = x;
                msg.y = y;
                msg.button = button;
                msg.pressed = pressed;
                msg.dx = dx;
                msg.dy = dy;
                msg.key = key;
                msg.modifiers = modifiers;
                msg.nativeVirtual = nv;
                msg.nativeScan = ns;
                msg.text = text;
                return m_client->sendInput(target, streamId, msg);
            });
        m_session = new ClassroomSession(*m_client, this);
        auto& config = VeyonCore::config();
        m_nativeDirectory = config.networkObjectDirectoryPlugin();
        config.setNetworkObjectDirectoryPlugin(uid());
    }
    const auto roomIcon = ClassBridgeTransport::brandIcon();
    Q_UNUSED(roomIcon)
    m_features.append(Feature(QStringLiteral("ClassBridgeRoom"), Feature::Flag::Action | Feature::Flag::Master,
        RoomAction, {}, QStringLiteral("公网课堂"), {}, QStringLiteral("通过 KLXOI 登录、自动进入课次及结束课堂"),
        QStringLiteral(":/koala/logo-64.png")));
    m_features.append(Feature(QStringLiteral("KoalaDisplaySettings"), Feature::Flag::Action | Feature::Flag::Master,
        QUuid("5e8c021e-e565-46f7-a515-cd47372ef561"), {}, QStringLiteral("画面设置"), {}, QStringLiteral("监控、远控及广播的实时画面设置"),
        QStringLiteral(":/core/icons/64x64/computer.png")));
    QTimer::singleShot(0, this, [this, initialLaunchUrl] {
        auto* master = VeyonCore::instance()->findChild<VeyonMasterInterface*>();
        if (master) {
            master->mainWindow()->setWindowTitle(QStringLiteral("考拉熊电子教室-老师端"));
            master->mainWindow()->setWindowIcon(ClassBridgeTransport::brandIcon());
        }
        if (m_client && m_client->valid()) {
            if (!m_dialog) m_dialog = new RoomDialog(*m_client, true, master ? master->mainWindow() : nullptr);
            const auto snap = m_client->snapshot();
            if (!initialLaunchUrl.isEmpty()) {
                m_dialog->handleLaunchUrl(initialLaunchUrl);
            } else if (!snap.value("oidc_issuer").toString().isEmpty() && snap.value("has_saved_session").toBool()) {
                m_client->command({{"action", "restore_sso"}});
            } else {
                m_dialog->show();
            }
        }
    });
    m_features.append(Feature(QStringLiteral("ClassBridgeLanAuthentication"), Feature::Flag::Action | Feature::Flag::Master,
        LanAuthenticationAction, {}, QStringLiteral("局域网认证"), {}, QStringLiteral("登录局域网学生端，或重新加载局域网认证密钥"),
        QStringLiteral(":/core/icons/64x64/computer.png")));
    auto* translator = new QTranslator(this);
    if (translator->load(QStringLiteral("veyon_zh_CN"), VeyonCore::translationsDirectory()))
        QCoreApplication::installTranslator(translator);
}

ClassBridgePlugin::~ClassBridgePlugin() {
    ClassBridgeTransport::setInputSender({});
    ClassBridgeTransport::setBinarySender({});
    ClassBridgeTransport::setSender({}, {});
    delete m_session;
    if (m_dialog) delete m_dialog;
}

void ClassBridgePlugin::applySession(const QJsonObject& session) {
    auto& config = VeyonCore::config();
    const QDir root(session.value("session_dir").toString());
    config.setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
    config.setPrivateKeyBaseDir(root.filePath(QStringLiteral("private")));
    config.setPublicKeyBaseDir(root.filePath(QStringLiteral("public")));
    config.setLocalConnectOnly(true);
    config.setFirewallExceptionEnabled(false);
    config.setVeyonServerPort(session.value("veyon_port").toInt());
    config.setVncServerPort(session.value("vnc_port").toInt());
    config.setFeatureWorkerManagerPort(session.value("worker_port").toInt());
    config.setAccessRestrictedToUserGroups(false);
    config.setAccessControlRulesProcessingEnabled(false);
    config.setAccessControlForMasterEnabled(false);
    config.setHideLocalComputer(false);
    config.setHideOwnSession(false);
    config.setUserConfigurationDirectory(root.filePath(QStringLiteral("config")));
    config.setMultiSessionModeEnabled(false);
    config.setComputerMonitoringUpdateInterval(1000);
}

bool ClassBridgePlugin::startFeature(VeyonMasterInterface& master, const Feature& feature, const ComputerControlInterfaceList&) {
    if (feature.name() == "KoalaDisplaySettings") { ClassBridgeTransport::showDisplaySettings(master.mainWindow()); return true; }
    if (feature.uid() == LanAuthenticationAction) {
        if (VeyonCore::instance()->initAuthentication()) {
            for (const auto& computer : master.allComputerControlInterfaces())
                if (!ClassBridgeTransport::isClassroomComputer(computer))
                    ClassBridgeTransport::startConnection(computer.data(), computer->scaledFramebufferSize(), computer->updateMode());
        } else QMessageBox::warning(master.mainWindow(), QStringLiteral("局域网认证"), QStringLiteral("局域网认证未完成，请检查 Veyon 配置器中的认证设置和密钥权限。"));
        return true;
    }
    if (feature.uid() != RoomAction) return false;
    if (!m_client || !m_client->valid()) {
        QMessageBox::warning(master.mainWindow(), QStringLiteral("课堂启动失败"),
            m_client ? m_client->error() : QStringLiteral("课堂客户端尚未初始化"));
        return false;
    }
    if (!m_dialog) m_dialog = new RoomDialog(*m_client, true, master.mainWindow());
    ApplicationInstance::showWindow(m_dialog);
    return true;
}

NetworkObjectDirectory* ClassBridgePlugin::createNetworkObjectDirectory(QObject* parent) {
    auto* directory = new ClassBridgeDirectory([this] { return m_client ? m_client->snapshot() : QJsonObject{}; }, parent);
    directory->setNativeDirectory(VeyonCore::networkObjectDirectoryManager().createDirectory(
        m_nativeDirectory == uid() ? Plugin::Uid{} : m_nativeDirectory, directory));
    return directory;
}
