#include "DisplaySettings.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

bool DisplaySettings::initialize(const QString& defaultsPath, QSettings& settings, QString& error) {
    QFile file(defaultsPath);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("无法读取默认画质配置：%1").arg(file.errorString());
        return false;
    }
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        error = QStringLiteral("默认画质配置不是有效的 JSON 对象。");
        return false;
    }
    const auto master = document.object().value(QStringLiteral("Master")).toObject();
    const QStringList keys{QStringLiteral("ComputerMonitoringImageQuality"), QStringLiteral("RemoteAccessImageQuality")};
    // 先校验完整配置，再写入，避免错误的安装配置造成部分初始化。
    for (const auto& key : keys) {
        const auto value = master.value(key);
        if (!value.isDouble() || value.toDouble() != value.toInt(-1) || value.toInt(-1) < 0 || value.toInt(-1) > 4) {
            error = QStringLiteral("默认画质配置中的 %1 必须是 0 至 4 的整数。").arg(key);
            return false;
        }
    }
    settings.setFallbacksEnabled(false);
    for (const auto& key : keys) {
        const auto path = QStringLiteral("Master/") + key;
        if (!settings.contains(path)) settings.setValue(path, master.value(key).toInt());
    }
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        error = QStringLiteral("无法保存画质配置，请使用管理员权限运行安装程序。");
        return false;
    }
    return true;
}
