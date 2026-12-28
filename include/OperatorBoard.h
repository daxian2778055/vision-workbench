#pragma once

#include <QString>

#include "StatisticsReport.h"

/// WS-11 操作员看板：把统计报表同源汇总与执行器节拍换算成看板数值（纯逻辑、可单测）。
///
/// 口径（与统计报表一致，勿凭直觉改）：
///  · 轮次/良率来自 StatisticsReport::compute（与「统计报表」对话框同一查询、同一计算）；
///  · 节拍 = 当前流程执行器平均轮耗时（ms，FlowRuntimeStats::avgRoundMs）；无轮次为 0；
///  · UPH = 3600 * 1000 / 节拍（向下取整）；节拍为 0 时 UPH 为 0；
///  · 没有轮次数据时 hasRounds=false：良率/节拍/UPH 显示 "--"，不显示 0% 或 0 误导。
struct OperatorBoardValues {
    bool hasRounds = false;
    int totalRounds = 0;
    int okRounds = 0;
    int ngRounds = 0;
    double yieldPercent = 0.0;
    double cycleMs = 0.0;
    int uph = 0;
    QString flowName;   ///< 统计的流程（空 = 全部流程）
};

namespace OperatorBoard {
/// 由统计汇总 + 平均轮耗时（ms）计算看板数值
OperatorBoardValues compute(const StatisticsReport::Summary &summary, double avgRoundMs,
                            const QString &flowName = QString());
/// 看板各格显示文本（无数据时 "--"）
QString totalRoundsText(const OperatorBoardValues &v);
QString okRoundsText(const OperatorBoardValues &v);
QString ngRoundsText(const OperatorBoardValues &v);
QString yieldText(const OperatorBoardValues &v);
QString cycleText(const OperatorBoardValues &v);
QString uphText(const OperatorBoardValues &v);
}
