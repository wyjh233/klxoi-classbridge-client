#include "ClassBridgeFeaturePolicy.h"
#include "ClassBridgeTransport.h"
#include <QAbstractItemModel>
#include <QSet>
#include <QVariant>

namespace ClassBridgeFeaturePolicy {
bool requiresLan(Feature::Uid uid) {
    // 固定版本 Veyon 的电源和系统会话操作，包含所有关机子项。
    static const QSet<QUuid> features{
        QUuid("f483c659-b5e7-4dbc-bd91-2c9403e70ebd"), // 开机
        QUuid("4f7d98f0-395a-4fff-b968-e49b8d0f748c"), // 重启
        QUuid("6f5a27a0-0e2f-496e-afcc-7aae62eede10"), // 关机
        QUuid("a88039f2-6716-40d8-b4e1-9f5cd48e91ed"), // 立即关机
        QUuid("09bcb3a1-fc11-4d03-8cf1-efd26be8655b"), // 更新后关机
        QUuid("ea2406be-d5c7-42b8-9f04-53469d3cc34c"), // 确认后关机
        QUuid("352de795-7fc4-4850-bc57-525bcb7033f5"), // 延时关机
        QUuid("7310707d-3918-460d-a949-65bd152cb958"), // 登录
        QUuid("7311d43d-ab53-439e-a03a-8cb25f7ed526"), // 注销
    };
    return features.contains(uid);
}

ComputerControlInterfaceList targets(const Feature& feature, const ComputerControlInterfaceList& computers) {
    if (!ClassBridgeTransport::enabled() || !requiresLan(feature.uid())) return computers;
    ComputerControlInterfaceList result;
    for (const auto& computer : computers)
        if (!ClassBridgeTransport::isClassroomComputer(computer)) result.append(computer);
    return result;
}

bool available(const Feature& feature, const ComputerControlInterfaceList& computers) {
    return !ClassBridgeTransport::enabled() || !requiresLan(feature.uid()) || !targets(feature, computers).isEmpty();
}

ComputerControlInterfaceList selectedOrAll(VeyonMasterInterface& master) {
    const auto selected = master.selectedComputerControlInterfaces();
    return selected.isEmpty() ? master.filteredComputerControlInterfaces() : selected;
}

void updateControl(QObject* control, const Feature& feature, const ComputerControlInterfaceList& computers) {
    if (!ClassBridgeTransport::enabled() || !requiresLan(feature.uid())) return;
    control->setProperty("enabled", available(feature, computers));
    control->setProperty("toolTip", feature.description() + QStringLiteral("\n仅对局域网设备执行，公网设备不支持此操作。"));
}

void bindControl(QObject* control, const Feature& feature, QAbstractItemModel* model,
                 std::function<ComputerControlInterfaceList()> computers) {
    if (!ClassBridgeTransport::enabled() || !requiresLan(feature.uid())) return;
    const auto update = [control, feature, computers] { updateControl(control, feature, computers()); };
    // 跟随当前列表的筛选和设备变化更新，工具栏仍按 Veyon 的规则作用于当前列表。
    QObject::connect(model, &QAbstractItemModel::rowsInserted, control, update);
    QObject::connect(model, &QAbstractItemModel::rowsRemoved, control, update);
    QObject::connect(model, &QAbstractItemModel::modelReset, control, update);
    QObject::connect(model, &QAbstractItemModel::layoutChanged, control, update);
    update();
}
}
