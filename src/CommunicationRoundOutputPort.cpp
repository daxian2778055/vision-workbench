#include "CommunicationRoundOutputPort.h"

#include "CommunicationManager.h"

vfp::domain::RoundDelivery CommunicationRoundOutputPort::deliver(
    const vfp::domain::RoundResult &result,
    const std::shared_ptr<FlowRunContext> &flow)
{
    vfp::domain::RoundDelivery delivery;
    delivery.runId = result.runId;
    delivery.roundId = result.roundId;
    if (!m_manager) {
        delivery.accepted = false;
        delivery.diagnostic = QStringLiteral("通信管理器已销毁，轮次结果无法交付");
        return delivery;
    }
    if (result.aborted) {
        // 中止轮不上报（执行器已跳过，这里防御性保持同一口径）。
        delivery.accepted = true;
        return delivery;
    }
    // 与既有 reportHandler 同一入队点：机器键由冻结 RoundResult 生成，不另拼 payload。
    delivery.accepted = m_manager->postEnabledSendEvents(
        vfp::domain::machineValues(result), result.flowName, flow,
        vfp::domain::SendToken{flow.get(), result.runId, result.roundId});
    if (!delivery.accepted)
        delivery.diagnostic = QStringLiteral("轮次结果未能入队通信发送");
    return delivery;
}
