#pragma once
#include "ClassBridgeApi.h"
#include "NetworkObjectDirectory.h"
#include <QJsonObject>
#include <functional>

class CLASSBRIDGE_TRANSPORT_API ClassBridgeDirectory : public NetworkObjectDirectory {
public:
    static const QUuid RoomLocation;
    ClassBridgeDirectory(std::function<QJsonObject()> snapshot, QObject* parent);
    void setNativeDirectory(NetworkObjectDirectory* directory);
    void update() override;
    void fetchObjects(const NetworkObject& object) override;
    QVariant queryObjectAttribute(NetworkObject::Uid uid, NetworkObject::Attribute attribute) override;
    NetworkObjectList queryObjects(NetworkObject::Type type, NetworkObject::Attribute attribute, const QVariant& value) override;
    NetworkObjectList queryParents(const NetworkObject& child) override;
private:
    void synchronize();
    void copyChildren(const NetworkObject& parent, int depth);
    NetworkObjectDirectory* m_native = nullptr;
    std::function<QJsonObject()> m_snapshot;
};
