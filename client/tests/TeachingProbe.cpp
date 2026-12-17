#include "RustClient.h"
#include "ClassroomSession.h"
#include "ClassBridgeTransport.h"
#include "ClassBridgeMediaView.h"
#include "Computer.h"
#include "FeatureMessage.h"
#include "VeyonCore.h"
#include "VeyonConfiguration.h"
#include "FileChunkCodec.h"
#include <QApplication>
#include <QBuffer>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSocketNotifier>
#include <QSettings>
#include <QUuid>
#include <memory>
#include <vector>
#include <iostream>
int main(int argc, char** argv) {
    if (argc != 3) return 1;
#ifndef Q_OS_WIN
    if (const auto path = qEnvironmentVariable("KOALA_TEST_SYSTEM_SETTINGS"); !path.isEmpty())
        QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, path);
#endif
    if (QByteArray(argv[1]) == "settings") {
        QCoreApplication application(argc, argv);
        QSettings settings(
#ifdef Q_OS_WIN
            QSettings::Registry64Format,
#else
            QSettings::NativeFormat,
#endif
            QSettings::SystemScope, "Veyon Solutions", "Veyon");
        settings.setFallbacksEnabled(false);
        const auto values = QJsonDocument::fromJson(argv[2]).object();
        for (auto it = values.begin(); it != values.end(); ++it) settings.setValue(it.key(), it->toVariant());
        settings.sync();
        std::cout << QJsonDocument(QJsonObject{{"ok", settings.status() == QSettings::NoError}, {"file", settings.fileName()}}).toJson(QJsonDocument::Compact).constData() << std::endl;
        return settings.status() == QSettings::NoError ? 0 : 3;
    }
    VeyonCore::setupApplicationParameters(); QApplication application(argc, argv);
    VeyonCore core(&application, VeyonCore::Component::CLI, QStringLiteral("TeachingFunctionalProbe"));
    RustClient client(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    if (!client.valid()) { std::cerr << client.error().toStdString(); return 2; }
    ClassBridgeTransport::setSender([&client](const auto& command) { return client.command(command); }, [&client] { return client.snapshot(); });
    ClassBridgeTransport::setBinarySender([&client](const auto& command, const auto& data) { return client.sendBinary(command, data); });
    ClassroomSession session(client); QJsonArray replies;
    std::vector<std::unique_ptr<ClassBridgeMediaView>> views;
    QList<ComputerControlInterface::Pointer> monitors;
    QObject::connect(&session, &ClassroomSession::featureReply, &application, [&replies](QJsonObject meta, const QByteArray& data) {
        if (!data.isEmpty()) {
            QBuffer input; input.setData(data); input.open(QIODevice::ReadOnly); FeatureMessage reply;
            if (reply.isReadyForReceive(&input) && reply.receive(&input)) {
                QJsonObject args;
                for (auto it = reply.arguments().begin(); it != reply.arguments().end(); ++it) {
                    if (it->metaType().id() == QMetaType::QByteArray) {
                        auto value = it->toByteArray();
                        if (reply.argument(0x4342).toString() == "qcompress-zlib-9") { const auto uncompressed = FileChunkCodec::decompress(value); if (uncompressed) value = *uncompressed; }
                        args[it.key()] = QString::fromLatin1(value.toBase64());
                    } else args[it.key()] = QJsonValue::fromVariant(*it);
                }
                meta["uid"] = reply.featureUid().toString(QUuid::WithoutBraces); meta["command"] = int(reply.command()); meta["args"] = args;
            }
        }
        replies.append(meta);
    });
    QSocketNotifier input(0, QSocketNotifier::Read, &application);
    QObject::connect(&input, &QSocketNotifier::activated, &application, [&] {
        std::string line; if (!std::getline(std::cin, line)) { input.setEnabled(false); application.quit(); return; }
        QJsonObject response;
        if (line == "status") {
            response = client.snapshot(); response["replies"] = replies;
            response["monitor_quality"] = int(VeyonCore::config().computerMonitoringImageQuality());
            response["remote_quality"] = int(VeyonCore::config().remoteAccessImageQuality());
            QJsonArray monitorSizes, remoteSizes;
            for (const auto& monitor : monitors) { const auto image = ClassBridgeTransport::framebuffer(monitor); monitorSizes.append(QJsonArray{image.width(), image.height()}); }
            for (const auto& view : views) { const auto image = view->image(); remoteSizes.append(QJsonArray{image.width(), image.height()}); }
            response["monitor_sizes"] = monitorSizes; response["remote_sizes"] = remoteSizes;
        }
        else {
            auto command = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
            if (command.value("action") == "remote_test") {
                views.push_back(std::make_unique<ClassBridgeMediaView>(command.value("target").toString(), command.value("stream_id").toString(), true, true));
                response["ok"] = true;
            } else if (command.value("action") == "monitor_test") {
                auto monitor = ComputerControlInterface::Pointer::create(Computer(QUuid::createUuid(), "测试学生", "koala:" + command.value("target").toString()));
                ClassBridgeTransport::startConnection(monitor.data(), QSize(400, 300), ComputerControlInterface::UpdateMode::Monitoring);
                monitors.append(monitor); response["ok"] = true;
            } else if (command.value("action") == "feature_test") {
                FeatureMessage message(QUuid(command.value("uid").toString()), FeatureMessage::Command(command.value("command").toInt()));
                const auto args = command.value("args").toObject();
                for (auto it = args.begin(); it != args.end(); ++it) {
                    const auto object = it->toObject();
                    if (object.contains("uuid")) message.addArgument(it.key().toInt(), QUuid(object.value("uuid").toString()));
                    else if (object.contains("bytes")) message.addArgument(it.key().toInt(), QByteArray::fromBase64(object.value("bytes").toString().toLatin1()));
                    else message.addArgument(it.key().toInt(), it->toVariant());
                }
                if (message.hasArgument(2) && args.value("2").isObject()) message.addArgument(0x4342, "raw");
                QByteArray bytes; QBuffer output(&bytes); output.open(QIODevice::WriteOnly); message.sendPlain(&output);
                response["ok"] = client.sendBinary({{"action", "feature"}, {"targets", QJsonArray{command.value("target")}},
                    {"request_id", client.snapshot().value("member_id").toString() + ":" + message.featureUid().toString(QUuid::WithoutBraces)}}, bytes);
            } else response["ok"] = client.command(command);
            if (!response.value("ok").toBool()) response["error"] = client.error();
        }
        std::cout << QJsonDocument(response).toJson(QJsonDocument::Compact).constData() << std::endl;
    });
    const auto result = application.exec(); views.clear(); monitors.clear(); ClassBridgeTransport::setSender({}, {}); ClassBridgeTransport::setBinarySender({}); return result;
}
