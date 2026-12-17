#include "ApplicationInstance.h"
#include "FileChunkCodec.h"
#include "DisplaySettings.h"
#include "LaunchUrl.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QLocalSocket>
#include <QProcess>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>
#include <QtEndian>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void startProbe(QProcess& process, const QString& role) {
    process.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--instance-probe"), role});
    require(process.waitForStarted(3000), "无法启动实例测试进程");
}
void awaitOutput(QProcess& process, const QByteArray& marker) {
    QByteArray output;
    for (int attempt = 0; attempt < 20 && !output.contains(marker); ++attempt) {
        process.waitForReadyRead(250);
        output += process.readAllStandardOutput();
    }
    require(output.contains(marker), "实例进程未返回预期状态");
}
void stopProbe(QProcess& process) {
    process.kill();
    require(process.waitForFinished(3000), "无法结束实例测试进程");
}
void checkInstances() {
    const auto role = QStringLiteral("test-%1-student").arg(QCoreApplication::applicationPid());
    QProcess first, duplicate, teacher, restarted;
    startProbe(first, role);
    awaitOutput(first, "PRIMARY");
    startProbe(duplicate, role);
    require(duplicate.waitForFinished(7000), "重复启动未退出");
    require(duplicate.exitCode() == 0 && duplicate.readAllStandardOutput().contains("SECONDARY"), "重复启动创建了第二个实例");
    awaitOutput(first, "ACTIVATED");
    startProbe(teacher, role + QStringLiteral("-teacher"));
    awaitOutput(teacher, "PRIMARY");
    stopProbe(first);
    startProbe(restarted, role);
    awaitOutput(restarted, "PRIMARY");
    stopProbe(restarted);
    stopProbe(teacher);
    std::cout << "单实例、隐藏窗口恢复、角色隔离、崩溃后重启通过\n";
}
void checkSimultaneousStart() {
    const auto role = QStringLiteral("test-%1-race").arg(QCoreApplication::applicationPid());
    QProcess first, second;
    startProbe(first, role);
    startProbe(second, role);
    QByteArray firstOutput, secondOutput;
    for (int attempt = 0; attempt < 40; ++attempt) {
        first.waitForReadyRead(100);
        second.waitForReadyRead(100);
        firstOutput += first.readAllStandardOutput();
        secondOutput += second.readAllStandardOutput();
        if (firstOutput.contains("ACTIVATED") || secondOutput.contains("ACTIVATED")) break;
    }
    const bool firstPrimary = firstOutput.contains("PRIMARY");
    require(firstPrimary != secondOutput.contains("PRIMARY"), "并发启动产生多个主实例");
    auto& primary = firstPrimary ? first : second;
    auto& secondary = firstPrimary ? second : first;
    if (secondary.state() != QProcess::NotRunning) require(secondary.waitForFinished(7000), "并发启动的第二进程未退出");
    auto secondaryOutput = firstPrimary ? secondOutput : firstOutput;
    secondaryOutput += secondary.readAllStandardOutput();
    require(secondary.exitCode() == 0 && secondaryOutput.contains("SECONDARY"), "并发唤回失败");
    stopProbe(primary);
    std::cout << "并发启动竞争检查通过\n";
}
void checkCompression() {
    require(FileChunkCodec::available(), "缺少 zlib 解码器");
    QByteArray text;
    const QByteArray line = "class Student { public: int value = 2026; }; // classroom example\n";
    while (text.size() < FileChunkCodec::MaxChunkSize) text += line;
    text.truncate(FileChunkCodec::MaxChunkSize);
    const auto packed = FileChunkCodec::compress(text);
    require(packed.has_value(), "文本未压缩");
    require(FileChunkCodec::decompress(*packed) == std::optional<QByteArray>(text), "文件压缩往返不一致");
    auto corrupt = *packed;
    corrupt[corrupt.size() - 1] ^= 1;
    require(!FileChunkCodec::decompress(corrupt), "未拒绝损坏校验和");
    require(!FileChunkCodec::decompress(packed->chopped(1)), "未拒绝截断数据");
    require(!FileChunkCodec::decompress(*packed + 'x'), "未拒绝尾随数据");
    corrupt = *packed;
    qToBigEndian<quint32>(1, corrupt.data());
    require(!FileChunkCodec::decompress(corrupt), "未限制真实解压大小");
    qToBigEndian<quint32>(FileChunkCodec::MaxChunkSize + 1, corrupt.data());
    require(!FileChunkCodec::decompress(corrupt), "未拒绝超限解压声明");
    QByteArray random(FileChunkCodec::MaxChunkSize, Qt::Uninitialized);
    QRandomGenerator generator(2026);
    for (auto& value : random) value = static_cast<char>(generator.generate());
    require(!FileChunkCodec::compress(random), "不可压缩数据不应膨胀传输");
    require(!FileChunkCodec::compress({}), "空块不应额外压缩");
    require(!FileChunkCodec::compress(QByteArray(FileChunkCodec::MaxChunkSize + 1, 'x')), "不应压缩超限块");
    std::cout << "文件块压缩、完整性和解压上限检查通过；示例文本 " << text.size() << " -> " << packed->size() << " 字节\n";
}

void checkDisplaySettings() {
    QTemporaryDir directory;
    require(directory.isValid(), "无法创建画质检查目录");
    const auto defaults = directory.filePath(QStringLiteral("display-defaults.json"));
    require(QFile::copy(QStringLiteral(CLASSBRIDGE_DISPLAY_DEFAULTS_FILE), defaults), "无法复制安装默认画质配置");
    QFile file(defaults);
    require(file.open(QIODevice::ReadOnly), "无法读取画质配置");
    const auto original = file.readAll(); file.close();
    QSettings settings(directory.filePath(QStringLiteral("veyon.ini")), QSettings::IniFormat);
    QString error;
    require(DisplaySettings::initialize(defaults, settings, error), "首次画质初始化失败");
    require(settings.value("Master/ComputerMonitoringImageQuality").toInt() == 0, "监控默认画质不是无损");
    require(settings.value("Master/RemoteAccessImageQuality").toInt() == 0, "远控默认画质不是无损");
    settings.setValue("Master/ComputerMonitoringImageQuality", 3);
    settings.setValue("Master/RemoteAccessImageQuality", 0);
    settings.setValue("Authentication/Method", 42);
    require(DisplaySettings::initialize(defaults, settings, error), "升级画质初始化失败");
    require(settings.value("Master/ComputerMonitoringImageQuality").toInt() == 3 &&
        settings.value("Master/RemoteAccessImageQuality").toInt() == 0, "升级覆盖了已有画质，或把最高档 0 误认为未配置");
    require(settings.value("Authentication/Method").toInt() == 42, "初始化改动了画质以外的配置");
    require(file.open(QIODevice::ReadOnly) && file.readAll() == original, "初始化修改了原配置文件");
    file.close();
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "无法写入异常配置");
    file.write("{\"Master\":{\"ComputerMonitoringImageQuality\":2,\"RemoteAccessImageQuality\":9}}"); file.close();
    QSettings invalid(directory.filePath(QStringLiteral("invalid.ini")), QSettings::IniFormat);
    require(!DisplaySettings::initialize(defaults, invalid, error), "未拒绝越界画质");
    require(!invalid.contains("Master/ComputerMonitoringImageQuality"), "无效配置造成了部分写入");

    std::cout << "监控中等、远控提高一级和升级保留已有配置检查通过\n";
}

void checkLaunchUrls() {
    const auto teacherUrl = QStringLiteral("klxoi-teacher://launch?ticket=tk-t1&course=uuid-1&title=%E7%AE%97%E6%B3%95%E8%AF%BE");
    const auto parsedTeacher = parseLaunchUrl(teacherUrl, true);
    require(parsedTeacher.valid, "有效老师端唤起链接被误拒");
    require(parsedTeacher.ticket == "tk-t1" && parsedTeacher.courseId == "uuid-1", "老师端唤起参数解析错误");
    require(parsedTeacher.title == QStringLiteral("算法课"), "中文课程名解码错误");
    require(!parseLaunchUrl(teacherUrl, false).valid, "学生端未拒绝老师端唤起链接");

    const auto studentUrl = QStringLiteral("KLXOI-STUDENT://launch?ticket=tk-s1&course=42&title=C%2B%2B%E5%9F%BA%E7%A1%80");
    const auto parsedStudent = parseLaunchUrl(studentUrl, false);
    require(parsedStudent.valid && parsedStudent.ticket == "tk-s1" && parsedStudent.courseId == "42", "学生端唤起链接解析错误");
    require(parsedStudent.title == QStringLiteral("C++基础"), "学生端课程标题解码错误");
    require(!parseLaunchUrl(QStringLiteral("klxoi-student://launch?ticket=only"), false).valid, "缺少 course 时应拒绝");
    require(!parseLaunchUrl(QStringLiteral("klxoi-student://launch?course=only"), false).valid, "缺少 ticket 时应拒绝");
    require(!parseLaunchUrl(QStringLiteral("http://example.com/?ticket=a&course=b"), false).valid, "非自定义协议应拒绝");

    const QStringList args{QStringLiteral("KoalaTeaching-Student.exe"), QStringLiteral("--flag"), studentUrl};
    require(findLaunchUrlInArgs(args, false) == studentUrl, "命令行参数未提取到学生端唤起链接");
    require(findLaunchUrlInArgs(args, true).isEmpty(), "老师端误提取了学生端唤起链接");
    std::cout << "URL Scheme 解析与角色校验通过\n";
}

void checkLegacyActivationProtocol() {
    const auto role = QStringLiteral("test-%1-compat").arg(QCoreApplication::applicationPid());
    QProcess first, second;
    startProbe(first, role);
    awaitOutput(first, "PRIMARY");

    const auto root = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
        + QStringLiteral("/KoalaTeaching/instances");
#ifdef Q_OS_WIN
    const QString session = QStringLiteral(""); // Linux 测试路径下不走 Win32 branch
#else
    const QString session = qEnvironmentVariable("XDG_SESSION_ID") + qEnvironmentVariable("DISPLAY");
#endif
    const auto identity = QCryptographicHash::hash((root + session).toUtf8(), QCryptographicHash::Sha256).toHex().left(24);
    const auto socketName = QStringLiteral("classbridge-%1-%2").arg(role, QString::fromLatin1(identity));

    // 1. 发送早期旧版客户端使用的单字节 "A" 唤回帧
    QLocalSocket legacySocket;
    legacySocket.connectToServer(socketName);
    require(legacySocket.waitForConnected(3000), "无法连接单实例通道发送旧版唤回帧");
    require(legacySocket.write("A", 1) == 1 && legacySocket.waitForBytesWritten(3000), "写入旧版唤回帧失败");
    require(legacySocket.waitForReadyRead(3000) && legacySocket.readAll() == "OK", "旧版单字节唤回未返回 OK");
    awaitOutput(first, "ACTIVATED");

    // 2. 通过带 launchUrl 参数的新版 JSON 唤回帧拉起第二进程，确认透传启动 URL
    const auto launchUrl = QStringLiteral("klxoi-student://launch?ticket=compat-tk&course=uuid-9");
    second.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--instance-probe"), role, launchUrl});
    require(second.waitForStarted(3000), "无法启动新版带 URL 参数的次进程");
    require(second.waitForFinished(7000) && second.exitCode() == 0, "新版唤回次进程未正常退出");
    require(second.readAllStandardOutput().contains("SECONDARY"), "新版次进程未标识 SECONDARY");
    awaitOutput(first, ("URL:" + launchUrl).toUtf8());

    stopProbe(first);
    std::cout << "新旧单实例唤回协议兼容性检查通过\n";
}
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().value(1) == "--instance-probe") {
        ApplicationInstance instance(app.arguments().value(2));
        const auto result = instance.start(app.arguments().value(3));
        if (result == ApplicationInstance::Result::Activated) { std::cout << "SECONDARY" << std::endl; return 0; }
        if (result == ApplicationInstance::Result::Error) { std::cerr << instance.error().toStdString(); return 1; }
        QWidget window;
        window.showMinimized(); window.hide();
        instance.setActivationHandler([&window](const QString& url) {
            ApplicationInstance::showWindow(&window);
            if (!window.isVisible() || window.isMinimized()) std::exit(2);
            std::cout << "ACTIVATED" << std::endl;
            if (!url.isEmpty()) std::cout << "URL:" << url.toStdString() << std::endl;
        });
        std::cout << "PRIMARY" << std::endl;
        QTimer::singleShot(20000, &app, &QCoreApplication::quit);
        return app.exec();
    }
    try {
        checkInstances();
        checkSimultaneousStart();
        checkCompression();
        checkDisplaySettings();
        checkLaunchUrls();
        checkLegacyActivationProtocol();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "检查失败：" << error.what() << '\n';
        return 1;
    }
}
