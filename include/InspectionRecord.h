#pragma once

#include <QString>
#include <QDateTime>

/// 检测结果记录（"某流程的某算子跑出一轮结果"的最小描述）。
///
/// 为什么单独放一个**瘦**头文件：
/// FlowExecutor 需要按值持有本结构（每轮缓冲 m_pendingResults、轮末整批落库），
/// 而它原先必须 #include "AppDatabase.h" 才能拿到完整类型——那会把 <QSqlDatabase> 等
/// QtSql 依赖带进执行器的头文件，于是"改任何一个核心头"都会触发大规模重编
/// （本地实测 369s、runner 上要二十多分钟）。本文件只依赖 QString/QDateTime，
/// 数据库侧与执行器侧各自包含即可。
struct InspectionRecord {
    int id = 0;
    QString flowName;
    QString nodeName;
    bool passed = false;
    QString value;
    QDateTime timestamp;
    /// OP-022：轮次身份。空 runId / roundId=0 表示旧历史行、手工/预览单条写入
    /// 或无 RoundResult 的同步局部执行，不得伪造轮次。当前 runId 是运行会话 UUID，
    /// roundId 是该 run 内从 1 开始的序号；历史行可能保留 flowName#sequence 文本，
    /// 读取时不得推断或改写其格式。
    QString runId;
    quint64 roundId = 0;
};

/// 「整轮汇总」记录的节点名（每轮一条，供报表按**轮**统计良率）。
///
/// 为什么需要它：检测结果默认是"每节点一条"且没有轮次标识，据此只能算出
/// **节点执行通过率**，算不出客户真正要看的**良率**。FlowExecutor 在轮末追加一条本标记的记录
/// （passed = 本轮无失败节点，value = "OK"/"NG"），报表据此按轮统计。每轮多一条记录
/// （与当轮其它记录同一个事务）开销可忽略。
inline const QString kRoundSummaryNodeName = QStringLiteral("(整轮汇总)");
