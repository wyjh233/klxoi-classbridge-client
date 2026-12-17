#pragma once
#include "FeatureProviderInterface.h"

namespace ClassBridgeFileTransfer {
FeatureMessage encodeForComputer(const FeatureMessage& message, const ComputerControlInterface::Pointer& computer);
void sendFeatureMessage(const FeatureMessage& message, const ComputerControlInterfaceList& computers);
void sendToComputer(const ComputerControlInterface::Pointer& computer, const FeatureMessage& message);
void sendFeatureMessageReply(VeyonWorkerInterface& worker, const FeatureMessage& reply);
bool decode(const FeatureMessage& incoming, FeatureMessage& decoded);
}
