#pragma once
#include "ClassBridgeApi.h"
#include "FeatureProviderInterface.h"
#include "VeyonMasterInterface.h"
#include <QIcon>
#include <QJsonObject>
#include <QImage>
#include <functional>
namespace ClassBridgeTransport {
using BinarySender = std::function<bool(const QJsonObject&, const QByteArray&)>;
using InputSender = std::function<bool(const QString&, const QString&, unsigned int, int, int, int, bool, int, int, int, int, unsigned int, unsigned int, const QString&)>;
CLASSBRIDGE_TRANSPORT_API QIcon brandIcon();
CLASSBRIDGE_TRANSPORT_API void setSender(std::function<bool(const QJsonObject&)> sender, std::function<QJsonObject()> snapshot);
CLASSBRIDGE_TRANSPORT_API void setBinarySender(BinarySender sender);
CLASSBRIDGE_TRANSPORT_API void setInputSender(InputSender sender);
CLASSBRIDGE_TRANSPORT_API bool sendCommand(const QJsonObject& command);
CLASSBRIDGE_TRANSPORT_API bool sendBinary(const QJsonObject& command, const QByteArray& data);
CLASSBRIDGE_TRANSPORT_API bool sendTypedInput(const QString& target, const QString& streamId, unsigned int kind, int x, int y, int button, bool pressed, int dx, int dy, int key, int modifiers, unsigned int nativeVirtual, unsigned int nativeScan, const QString& text);
CLASSBRIDGE_TRANSPORT_API QJsonObject session();
CLASSBRIDGE_TRANSPORT_API bool enabled();
CLASSBRIDGE_TRANSPORT_API bool initializeAuthentication();
CLASSBRIDGE_TRANSPORT_API int localServerPort();
CLASSBRIDGE_TRANSPORT_API QString memberId(const ComputerControlInterface::Pointer& computer);
CLASSBRIDGE_TRANSPORT_API bool isClassroomComputer(const ComputerControlInterface::Pointer& computer);
CLASSBRIDGE_TRANSPORT_API ComputerControlInterface::State state(const ComputerControlInterface::Pointer& computer);
CLASSBRIDGE_TRANSPORT_API QImage framebuffer(const ComputerControlInterface::Pointer& computer, bool scaled = false);
CLASSBRIDGE_TRANSPORT_API QSize screenSize(const ComputerControlInterface::Pointer& computer);
CLASSBRIDGE_TRANSPORT_API bool queueEmpty(const ComputerControlInterface::Pointer& computer);
CLASSBRIDGE_TRANSPORT_API void startConnection(ComputerControlInterface* computer, QSize size, ComputerControlInterface::UpdateMode mode, bool localSession = false);
CLASSBRIDGE_TRANSPORT_API void sendFeatureMessage(const FeatureMessage& message, const ComputerControlInterfaceList& computers);
CLASSBRIDGE_TRANSPORT_API void sendComputerFeature(const FeatureMessage& message, const ComputerControlInterface::Pointer& computer);
CLASSBRIDGE_TRANSPORT_API void dispatchFeatureReply(const QString& member, const QByteArray& data);
CLASSBRIDGE_TRANSPORT_API void updateMemberState(const QString& member, const QJsonObject& metadata);
CLASSBRIDGE_TRANSPORT_API void updateMemberScreens(const QString& member, const QJsonArray& screens, const QJsonArray& activeFeatures);
CLASSBRIDGE_TRANSPORT_API void publishFrame(const QString& stream, const QString& source, const QImage& image);
CLASSBRIDGE_TRANSPORT_API QImage streamFrame(const QString& stream);
CLASSBRIDGE_TRANSPORT_API void publishCursor(const QString& stream, const QJsonObject& cursor, const QByteArray& image);
CLASSBRIDGE_TRANSPORT_API void publishCursorFields(const QString& stream, bool visible, int x, int y, int hotX, int hotY, double scale, const QByteArray& image);
CLASSBRIDGE_TRANSPORT_API QJsonObject streamCursor(const QString& stream);
CLASSBRIDGE_TRANSPORT_API QImage streamCursorImage(const QString& stream);
CLASSBRIDGE_TRANSPORT_API void resetMedia();
CLASSBRIDGE_TRANSPORT_API void refreshMonitoring();
CLASSBRIDGE_TRANSPORT_API void invalidateStream(const QString& stream);
CLASSBRIDGE_TRANSPORT_API void openRemoteAccess(const ComputerControlInterface::Pointer& computer, bool viewOnly, QWidget* parent = nullptr);
CLASSBRIDGE_TRANSPORT_API void showDisplaySettings(QWidget* parent = nullptr);
CLASSBRIDGE_TRANSPORT_API void loadDisplaySettings(int& monitorQuality, int& remoteQuality, int& monitorIntervalMs);
CLASSBRIDGE_TRANSPORT_API void noteRemoteClipboard(const QString& text, const QImage& image);
CLASSBRIDGE_TRANSPORT_API bool shouldSuppressClipboardEcho(const QString& text, const QImage& image);
CLASSBRIDGE_TRANSPORT_API bool startDemo(VeyonMasterInterface& master, const Feature& feature, ComputerControlInterfaceList& computers, int screen);
CLASSBRIDGE_TRANSPORT_API bool stopDemo(const Feature& feature, ComputerControlInterfaceList& computers);
CLASSBRIDGE_TRANSPORT_API bool handlesDemo(Feature::Uid uid);
CLASSBRIDGE_TRANSPORT_API bool demoActive(Feature::Uid uid);
CLASSBRIDGE_TRANSPORT_API QImage demoSourceFrame(bool& external, int screen);
CLASSBRIDGE_TRANSPORT_API void publishDemoFrame(const QImage& image);
CLASSBRIDGE_TRANSPORT_API bool acceptDemoState(const QJsonObject& state);
CLASSBRIDGE_TRANSPORT_API bool isCurrentDemo(const QString& id);
CLASSBRIDGE_TRANSPORT_API void demoEnded();
}
