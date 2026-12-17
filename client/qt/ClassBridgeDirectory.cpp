#include "ClassBridgeDirectory.h"
#include <QJsonArray>
#include <QTimer>

const QUuid ClassBridgeDirectory::RoomLocation(QStringLiteral("b7459c0b-ec38-49c3-8d4a-cb1de5635a51"));

ClassBridgeDirectory::ClassBridgeDirectory(std::function<QJsonObject()> snapshot, QObject* parent)
    : NetworkObjectDirectory(parent), m_snapshot(std::move(snapshot)) {
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &ClassBridgeDirectory::synchronize);
    timer->start(500);
}

void ClassBridgeDirectory::setNativeDirectory(NetworkObjectDirectory* directory) {
    m_native = directory;
    if (m_native) m_native->setParent(this);
    update();
}

void ClassBridgeDirectory::update() {
    if (m_native) m_native->update();
    synchronize();
}

void ClassBridgeDirectory::copyChildren(const NetworkObject& parent, int depth) {
    if (!m_native || depth >= 64) return;
    const auto children = m_native->objects(parent);
    replaceObjects(children, parent);
    for (const auto& child : children) {
        if (child.isContainer()) copyChildren(child, depth + 1);
        if (child.isPopulated()) setObjectPopulated(child);
    }
}

void ClassBridgeDirectory::synchronize() {
    // 公网房间关闭时保留原生目录，LDAP 等后端仍按原生方式延迟加载。
    NetworkObjectList roots = m_native ? m_native->objects(m_native->rootObject()) : NetworkObjectList{};
    const auto state = m_snapshot ? m_snapshot() : QJsonObject{};
    const bool open = state.value("phase").toString() == "open";
    const NetworkObject room(NetworkObject::Type::Location,
        open ? QStringLiteral("公网课堂 · %1").arg(state.value("course").toObject().value("title").toString()) : QStringLiteral("公网课堂（未开启）"),
        {}, {}, {}, RoomLocation);
    roots.append(room);
    replaceObjects(roots, rootObject());
    for (const auto& root : roots) {
        if (root.uid() == RoomLocation) continue;
        if (root.isContainer()) copyChildren(root, 0);
        if (root.isPopulated()) setObjectPopulated(root);
    }
    NetworkObjectList members;
    if (open) for (const auto& value : state.value("members").toArray()) {
        const auto member = value.toObject();
        if (member.value("role").toString() != "student" || member.value("id") == state.value("member_id")) continue;
        members.append(NetworkObject(NetworkObject::Type::Host, member.value("nickname").toString(),
            QStringLiteral("koala:%1").arg(member.value("id").toString()), {}, {},
            QUuid(member.value("id").toString()), RoomLocation));
    }
    replaceObjects(members, room);
    setObjectPopulated(room);
}

void ClassBridgeDirectory::fetchObjects(const NetworkObject& object) {
    if (m_native && object.uid() != RoomLocation) m_native->fetchObjects(object);
    synchronize();
}

QVariant ClassBridgeDirectory::queryObjectAttribute(NetworkObject::Uid uid, NetworkObject::Attribute attribute) {
    const auto native = m_native ? m_native->queryObjectAttribute(uid, attribute) : QVariant{};
    return native.isValid() ? native : NetworkObjectDirectory::queryObjectAttribute(uid, attribute);
}

NetworkObjectList ClassBridgeDirectory::queryObjects(NetworkObject::Type type, NetworkObject::Attribute attribute, const QVariant& value) {
    auto result = m_native ? m_native->queryObjects(type, attribute, value) : NetworkObjectList{};
    for (const auto& object : NetworkObjectDirectory::queryObjects(type, attribute, value))
        if (!result.contains(object)) result.append(object);
    return result;
}

NetworkObjectList ClassBridgeDirectory::queryParents(const NetworkObject& child) {
    if (child.uid() == RoomLocation || child.parentUid() == RoomLocation)
        return NetworkObjectDirectory::queryParents(child);
    return m_native ? m_native->queryParents(child) : NetworkObjectList{};
}
