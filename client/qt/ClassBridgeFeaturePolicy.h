#pragma once
#include "Feature.h"
#include "ComputerControlInterface.h"
#include <functional>

class QAbstractItemModel;
class VeyonMasterInterface;

namespace ClassBridgeFeaturePolicy {
bool requiresLan(Feature::Uid uid);
ComputerControlInterfaceList targets(const Feature& feature, const ComputerControlInterfaceList& computers);
bool available(const Feature& feature, const ComputerControlInterfaceList& computers);
ComputerControlInterfaceList selectedOrAll(VeyonMasterInterface& master);
void updateControl(QObject* control, const Feature& feature, const ComputerControlInterfaceList& computers);
void bindControl(QObject* control, const Feature& feature, QAbstractItemModel* model,
                 std::function<ComputerControlInterfaceList()> computers);
}
