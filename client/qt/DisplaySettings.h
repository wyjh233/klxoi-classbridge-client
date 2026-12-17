#pragma once
#include <QString>

class QSettings;

namespace DisplaySettings {
// 安装时只初始化缺失项；后续升级和启动保留教师保存的画质。
bool initialize(const QString& defaultsPath, QSettings& settings, QString& error);
}
