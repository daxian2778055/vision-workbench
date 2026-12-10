#pragma once

#include "RoundResult.h"

#include <QPointer>

class CommunicationManager;

/// OP-022 生产输出端口：把冻结轮结果交给唯一通信入队点（CommunicationManager）。
/// 只负责入队与同步回执；异步发送写失败仍由执行器轮末结算，不在端口内伪造成同步结果。
class CommunicationRoundOutputPort final : public vfp::domain::IRoundOutputPort
{
public:
    explicit CommunicationRoundOutputPort(CommunicationManager *manager)
        : m_manager(manager) {}

    vfp::domain::RoundDelivery deliver(
        const vfp::domain::RoundResult &result,
        const std::shared_ptr<FlowRunContext> &flow) override;

private:
    QPointer<CommunicationManager> m_manager;   ///< 应用层持有；销毁后回执失败而不是悬垂
};
