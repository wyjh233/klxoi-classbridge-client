#include "CheckableItemProxyModel.h"
#include "Configuration/JsonStore.h"
#include "FeatureManager.h"
#include "NetworkObjectDirectory.h"
#include "NetworkObjectDirectoryManager.h"
#include "NetworkObjectTreeModel.h"
#include "VeyonConfiguration.h"
#include "VeyonMasterInterface.h"
#include <QApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSocketNotifier>
#include <iostream>

// 通过真实插件按钮开房，并读取 Veyon 实际采用的目录与认证配置。
class TestMaster : public VeyonMasterInterface {
public:
    TestMaster() : VeyonMasterInterface(nullptr), m_local(Computer()) {}
    QWidget* mainWindow() override { return &m_window; }
    Configuration::Object* userConfigurationObject() override { return nullptr; }
    void reloadSubFeatures() override {}
    ComputerControlInterface& localSessionControlInterface() override { return m_local; }
    const ComputerControlInterfaceList& allComputerControlInterfaces() const override { return m_empty; }
    ComputerControlInterfaceList selectedComputerControlInterfaces() const override { return {}; }
    ComputerControlInterfaceList filteredComputerControlInterfaces() const override { return {}; }
private:
    QWidget m_window;
    ComputerControlInterface m_local;
    ComputerControlInterfaceList m_empty;
};

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    qputenv("VEYON_CLASSROOM_CONFIG", argv[2]);
    VeyonCore::setupApplicationParameters();
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    VeyonCore core(&app, VeyonCore::Component::Master, QStringLiteral("ClassBridgeMasterProbe"));
    if (!core.initAuthentication()) return 2;
    TestMaster master;
    const auto& feature = VeyonCore::featureManager().feature(
        QUuid(QStringLiteral("dd558a3c-05a3-469e-8416-a6e3c6680f40")));
    VeyonCore::featureManager().startFeature(master, feature, {});
    auto* start = master.mainWindow()->findChild<QPushButton*>(QStringLiteral("room-start"));
    auto* stop = master.mainWindow()->findChild<QPushButton*>(QStringLiteral("room-stop"));
    auto* room = master.mainWindow()->findChild<QLabel*>(QStringLiteral("room-code"));
    auto* status = master.mainWindow()->findChild<QLabel*>(QStringLiteral("room-status"));
    auto* directory = VeyonCore::networkObjectDirectoryManager().configuredDirectory();
    if (!start || !stop || !room || !status || !directory) return 3;
    Configuration::JsonStore profileStore(Configuration::Store::Scope::System,
        QDir(VeyonCore::config().configurationTemplatesDirectory()).filePath(QStringLiteral("VeyonMaster.json")));
    Configuration::Object profile(&profileStore);
    NetworkObjectTreeModel tree(directory, &app);
    CheckableItemProxyModel checked(NetworkObjectModel::UidRole);
    checked.setSourceModel(&tree);
    checked.loadStates(profile.value(QStringLiteral("CheckedNetworkObjects"), QStringLiteral("UI"), {}).toJsonArray());
    const auto session = QDir(VeyonCore::config().privateKeyBaseDir()).absoluteFilePath(QStringLiteral(".."));
    QSocketNotifier input(0, QSocketNotifier::Read, &app);
    QObject::connect(&input, &QSocketNotifier::activated, &app, [&] {
        std::string line;
        if (!std::getline(std::cin, line)) { input.setEnabled(false); app.quit(); return; }
        QJsonObject response;
        if (line == "status") {
            response = room->parent()->property("teaching-snapshot").toJsonObject();
            directory->update();
            QJsonArray members;
            int locationRow = 0;
            for (const auto& location : directory->objects(directory->rootObject())) {
                int hostRow = 0;
                const auto parent = checked.index(locationRow++, 0);
                for (const auto& host : directory->objects(location)) {
                    const auto selected = checked.data(checked.index(hostRow++, 0, parent), Qt::CheckStateRole).toInt() == Qt::Checked;
                    members.append(QJsonObject{{"id", host.uid().toString(QUuid::WithoutBraces)},
                        {"nickname", host.name()}, {"port", host.hostAddress().section(':', -1).toInt()}, {"selected", selected}});
                }
            }
            response["directory_members"] = members;
            response["session_dir"] = QDir::cleanPath(session);
        } else {
            const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
            const auto command = request.value("action").toString();
            if (command == "start_sso") start->click();
            else if (command == "close_course") stop->click();
            response = {{"ok", command == "start_sso" || command == "close_course"}};
        }
        std::cout << QJsonDocument(response).toJson(QJsonDocument::Compact).constData() << std::endl;
    });
    return app.exec();
}
