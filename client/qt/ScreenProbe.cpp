#include "ComputerControlInterface.h"
#include "VeyonConfiguration.h"
#include "VeyonCore.h"
#include <QApplication>
#include <QDebug>
#include <QFile>
#include <QTimer>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (argc != 5) { qCritical() << "参数：端口 私钥根目录 截图路径 远控输入标记路径"; return 1; }
    VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("ClassBridgeScreenProbe"));
    VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
    VeyonCore::config().setPrivateKeyBaseDir(QString::fromLocal8Bit(argv[2]));
    qputenv("VEYON_AUTH_KEY_NAME", "classroom");
    if (!core.initAuthentication()) return 2;
    const auto screenshot = QString::fromLocal8Bit(argv[3]);
    const auto marker = QString::fromLocal8Bit(argv[4]);
    ComputerControlInterface connection(Computer({}, QStringLiteral("学生"), QStringLiteral("127.0.0.1")),
        QString::fromLocal8Bit(argv[1]).toInt());
    connection.start({}, ComputerControlInterface::UpdateMode::Live);
    QTimer poll;
    bool sent = false;
    QObject::connect(&poll, &QTimer::timeout, &app, [&] {
        if (!connection.hasValidFramebuffer()) return;
        if (!sent) {
            if (!connection.framebuffer().save(screenshot)) { app.exit(3); return; }
            connection.vncConnection()->mouseEvent(150, 150, 1);
            connection.vncConnection()->mouseEvent(150, 150, 0);
            // X11 keysym F8：测试窗口收到事件后写入标记文件，验证完整远控链路。
            connection.vncConnection()->keyEvent(0xffc5, true);
            connection.vncConnection()->keyEvent(0xffc5, false);
            sent = true;
        }
        if (QFile::exists(marker)) { qInfo() << "真实 Veyon 屏幕及键盘远控测试通过"; app.exit(0); }
    });
    poll.start(100);
    QTimer::singleShot(20000, &app, [&] {
        qCritical() << "屏幕或键盘远控测试超时，状态：" << connection.state(); app.exit(4);
    });
    const auto result = app.exec();
    connection.stop();
    return result;
}
