#pragma once

// OP-041：执行器与相机采集会话之间的受控轮次边界。
// 只传递执行器确实掌握的 run/round 身份；triggerId、应到帧数和 SDK 关联由具体
// 采集实现负责。接口在 worker 线程被调用，实现不得回调执行器或访问 GUI 对象。

#include "RoundResult.h"

#include <QString>

namespace vfp::domain {

struct RoundCaptureContext {
    QString runId;
    quint64 roundId = 0;
    QString flowName;
    /// 外部触发号（GlobalTriggerManager 单调序号）；0 = 非外部触发（手动/连续），
    /// 由采集端口自行分配轮级关联令牌。
    quint64 triggerId = 0;
};

class IRoundCapturePort
{
public:
    virtual ~IRoundCapturePort() = default;

    /// 轮首建立采集会话。返回 false 表示本轮不能在缺少采集保证的情况下继续；
    /// detail 由执行器作为可见 executionError 上报，不得静默吞掉。
    virtual bool beginCaptureRound(const RoundCaptureContext &context, QString *detail) = 0;

    /// 正常轮末结算。返回 true=采集链健康，false=存在缺帧/重复/错关联/端口故障；
    /// 实现可向 result.diagnostics 追加相机原因，并在异常时将 result.finalPassed 置 false。
    /// 不得修改 result.passed（算法/工件判定）。
    virtual bool finishCaptureRound(RoundResult &result) = 0;

    /// 人为停止、abandoned 或其他不完整轮次：撤销未结算会话，不伪造缺帧/OK 结论。
    virtual void cancelCaptureRound() = 0;
};

} // namespace vfp::domain
