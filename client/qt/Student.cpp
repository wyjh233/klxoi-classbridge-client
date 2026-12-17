#include "RoomDialog.h"
#include "ClassroomSession.h"
#include "ApplicationInstance.h"
#include "DisplaySettings.h"
#include "LaunchUrl.h"
#include "ClassBridgeTransport.h"
#include "VeyonCore.h"
#include <QApplication>
#include <QDir>
#include <QMessageBox>
#include <QSettings>
#include <QDebug>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationDisplayName(QStringLiteral("考拉熊电子教室-学生端"));
    app.setWindowIcon(ClassBridgeTransport::brandIcon());
    if (app.arguments().contains(QStringLiteral("--initialize-display-settings"))) {
        // 安装器已提权；直接写入原生 Veyon 的画质配置，不修改服务与防火墙。
        QSettings settings(
#ifdef Q_OS_WIN
            QSettings::Registry64Format,
#else
            QSettings::NativeFormat,
#endif
            QSettings::SystemScope, QStringLiteral("Veyon Solutions"), QStringLiteral("Veyon"));
        QString error;
        const auto defaults = QDir(app.applicationDirPath()).filePath(QStringLiteral("display-defaults.json"));
        if (!DisplaySettings::initialize(defaults, settings, error)) {
            qCritical().noquote() << error;
            return 1;
        }
        return 0;
    }

    const QString launchUrl = findLaunchUrlInArgs(app.arguments(), false);
    ApplicationInstance instance(QStringLiteral("student"));
    const auto result = instance.start(launchUrl);
    if (result == ApplicationInstance::Result::Activated) return 0;
    if (result == ApplicationInstance::Result::Error) {
        QMessageBox::critical(nullptr, QStringLiteral("课堂启动失败"), instance.error());
        return 1;
    }

    VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("KoalaTeachingStudent"));
    const auto deployment = qEnvironmentVariable("VEYON_CLASSROOM_CONFIG",
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("classroom.json")));
    RustClient client(QStringLiteral("student"), deployment);
    if (!client.valid()) {
        QMessageBox::critical(nullptr, QStringLiteral("课堂启动失败"), client.error());
        return 1;
    }
    ClassroomSession session(client);
    RoomDialog dialog(client, false);
    dialog.show();
    if (!launchUrl.isEmpty()) {
        dialog.handleLaunchUrl(launchUrl);
    }
    instance.setActivationHandler([&dialog](const QString& url) {
        ApplicationInstance::showWindow(&dialog);
        if (!url.trimmed().isEmpty()) {
            dialog.handleLaunchUrl(url);
        }
    });
    return app.exec();
}
