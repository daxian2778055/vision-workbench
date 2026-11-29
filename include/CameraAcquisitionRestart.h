#pragma once

namespace CameraAcquisitionRestart {
// 改格式必须停采集；即使改格式失败也恢复采集，但任何一步失败均不得报成功。
// 回调返回 bool，便于在无真机环境注入 SDK 错误；无虚调用或堆分配。
template <typename Stop, typename Change, typename Start>
bool apply(Stop stop, Change change, Start start)
{
    if (!stop())
        return false;
    const bool changed = change();
    const bool restarted = start();
    return changed && restarted;
}
}
