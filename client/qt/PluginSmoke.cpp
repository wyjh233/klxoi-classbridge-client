#include "PluginInterface.h"
#include "NetworkObjectDirectoryPluginInterface.h"
#include "FeatureProviderInterface.h"
#include <QCoreApplication>
#include <QPluginLoader>
#include <QDebug>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc != 2) return 1;
    QPluginLoader loader(QString::fromLocal8Bit(argv[1]));
    auto* object = loader.instance();
    if (!object) { qCritical().noquote() << loader.errorString(); return 2; }
    auto* plugin = qobject_cast<PluginInterface*>(object);
    if (!plugin || plugin->name() != QStringLiteral("考拉熊电子教室") ||
        !qobject_cast<NetworkObjectDirectoryPluginInterface*>(object) ||
        !qobject_cast<FeatureProviderInterface*>(object)) return 3;
    qInfo() << "考拉熊电子教室插件加载及接口检查通过";
    return 0;
}
