#pragma once
#include "FeatureProviderInterface.h"
#include "NetworkObjectDirectoryPluginInterface.h"
#include "PluginInterface.h"
#include "RustClient.h"
#include <memory>
#include <QPointer>

class RoomDialog;
class ClassroomSession;
class ApplicationInstance;

class ClassBridgePlugin : public QObject, public PluginInterface,
    public FeatureProviderInterface, public NetworkObjectDirectoryPluginInterface {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "io.classbridge.Veyon.Plugins.Rooms")
    Q_INTERFACES(PluginInterface FeatureProviderInterface NetworkObjectDirectoryPluginInterface)
public:
    explicit ClassBridgePlugin(QObject* parent = nullptr);
    ~ClassBridgePlugin() override;
    Plugin::Uid uid() const override { return QUuid(QStringLiteral("5a43dcef-7ff7-46ad-8c15-70b60e22b4bc")); }
    QVersionNumber version() const override { return QVersionNumber(0, 1, 0); }
    QString name() const override { return QStringLiteral("考拉熊电子教室"); }
    QString description() const override { return QStringLiteral("OJ 账号认证、自动课次及增量屏幕教学"); }
    QString vendor() const override { return QStringLiteral("考拉熊"); }
    QString copyright() const override { return QStringLiteral("考拉熊电子教室开发者"); }
    const FeatureList& featureList() const override { return m_features; }
    bool controlFeature(Feature::Uid, Operation, const QVariantMap&, const ComputerControlInterfaceList&) override { return false; }
    bool startFeature(VeyonMasterInterface& master, const Feature& feature, const ComputerControlInterfaceList&) override;
    QString directoryName() const override { return QStringLiteral("考拉熊电子教室 公网课堂与局域网"); }
    NetworkObjectDirectory* createNetworkObjectDirectory(QObject* parent) override;
private:
    void applySession(const QJsonObject& session);
    Plugin::Uid m_nativeDirectory;
    std::unique_ptr<ApplicationInstance> m_instance;
    std::unique_ptr<RustClient> m_client;
    FeatureList m_features;
    ClassroomSession* m_session = nullptr;
    QPointer<RoomDialog> m_dialog;
};
