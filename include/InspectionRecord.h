#pragma once

#include <QString>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QByteArray>
#include <QCryptographicHash>
#include <QStringList>

/// 检测结果记录（"某流程的某算子跑出一轮结果"的最小描述）。
///
/// 为什么单独放一个**瘦**头文件：
/// FlowExecutor 需要按值持有本结构（每轮缓冲 m_pendingResults、轮末整批落库），
/// 而它原先必须 #include "AppDatabase.h" 才能拿到完整类型——那会把 <QSqlDatabase> 等
/// QtSql 依赖带进执行器的头文件，于是"改任何一个核心头"都会触发大规模重编
/// （本地实测 369s、runner 上要二十多分钟）。本文件只依赖 QString/QDateTime，
/// 数据库侧与执行器侧各自包含即可。
/// OP-022：轮次身份一致性校验——DB 写、JSONL 读回放、查询入口必须共用同一套口径。
/// 两个维度要么都有效（runId 非空 且 roundId>0），要么都是"无轮次上下文"（runId 空 且 roundId=0）。
/// "半套身份"无法被 queryRoundResults 精确取回，必须拒绝，不能静默归到 NULL/0 历史行。
inline bool hasRoundIdentity(const QString &runId, quint64 roundId)
{
    return !runId.isEmpty() && roundId > 0;
}

inline bool isValidRoundIdentity(const QString &runId, quint64 roundId)
{
    const bool hasRun = !runId.isEmpty();
    const bool hasRound = roundId > 0;
    return (hasRun && hasRound) || (!hasRun && !hasRound);
}

struct InspectionRecord {
    int id = 0;
    QString flowName;
    QString nodeName;
    bool passed = false;
    QString value;
    QDateTime timestamp;
    /// 一次节点执行记录的稳定身份（UUID 或重放回退哈希）。
    /// 同一轮循环/子流程可以多次执行同一 nodeName，因此 nodeName 不是幂等键。
    /// 历史行和尚未启用身份的调用方为空；数据库唯一索引只约束非空 record_id。
    QString recordId;
    /// OP-022：轮次身份。空 runId / roundId=0 表示旧历史行、手工/预览单条写入
    /// 或无 RoundResult 的同步局部执行，不得伪造轮次。当前 runId 是运行会话 UUID，
    /// roundId 是该 run 内从 1 开始的序号；历史行可能保留 flowName#sequence 文本，
    /// 读取时不得推断或改写其格式。
    QString runId;
    quint64 roundId = 0;
    /// WS-06：本轮该节点实际写入/入队的图片路径（仅输出图像等存图节点有值）。
    /// 未存图、旧记录或大文件批次尚未落盘时为空串，不得用占位文字冒充路径。
    QString imagePath;
};

/// 为没有 recordId 的旧 JSONL 行生成确定性身份。
/// occurrence 是同一文件内“完全相同内容”的第几次出现（从 0 开始）：
/// 既保留循环中内容完全相同的多条真实记录，也使同一文件重复重放得到相同 ID。
inline QString legacyReplayRecordId(const InspectionRecord &record, int occurrence)
{
    const QStringList parts{
        record.runId,
        QString::number(record.roundId),
        record.flowName,
        record.nodeName,
        record.passed ? QStringLiteral("1") : QStringLiteral("0"),
        record.value,
        record.timestamp.isValid() ? record.timestamp.toUTC().toString(Qt::ISODateWithMs)
                                   : QString(),
        QString::number(qMax(0, occurrence)),
    };
    return QStringLiteral("legacy-") + QString::fromLatin1(
        QCryptographicHash::hash(parts.join(QLatin1Char('\x1f')).toUtf8(),
                                 QCryptographicHash::Sha256).toHex());
}

/// OP-022：把 spillBatchToDisk 写出的单行 JSONL 解析成记录。
/// 返回 false 的条件（重放工具必须逐行拒绝、不得跳过）：
///   ① 非法 JSON / 非对象；② 半套身份（runId 与 roundId 不同时有效）；
///   ③ runId 存在但不是字符串、roundId 存在但不是整数或 <=0。
/// 缺身份字段的行合法——表示历史/手工记录，重放时保持 NULL/0。
/// 与 AppDatabase 写侧共用 isValidRoundIdentity，避免读/写口径分叉。
inline bool parseInspectionReplayLine(const QByteArray &line, InspectionRecord *out,
                                      QString *error = nullptr)
{
    const auto fail = [error](const QString &why) {
        if (error) *error = why;
        return false;
    };
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("非法 JSONL 行"));
    const QJsonObject obj = doc.object();
    if (!out)
        return fail(QStringLiteral("无输出记录"));

    InspectionRecord r;
    r.flowName = obj.value(QStringLiteral("flow")).toString();
    r.nodeName = obj.value(QStringLiteral("node")).toString();
    r.passed = obj.value(QStringLiteral("passed")).toBool(false);
    r.value = obj.value(QStringLiteral("value")).toString();
    const QJsonValue recordId = obj.value(QStringLiteral("recordId"));
    if (obj.contains(QStringLiteral("recordId"))) {
        if (!recordId.isString() || recordId.toString().trimmed().isEmpty())
            return fail(QStringLiteral("recordId 必须是非空字符串"));
        r.recordId = recordId.toString();
    }
    const QJsonValue imagePath = obj.value(QStringLiteral("imagePath"));
    if (obj.contains(QStringLiteral("imagePath"))) {
        if (!imagePath.isString())
            return fail(QStringLiteral("imagePath 必须是字符串"));
        r.imagePath = imagePath.toString();
    }
    const QJsonValue stamp = obj.value(QStringLiteral("ts"));
    if (obj.contains(QStringLiteral("ts"))) {
        // 存在但类型不对/为空不能静默忽略：否则入库时间会变成导入时刻，历史追溯失真。
        if (!stamp.isString() || stamp.toString().isEmpty())
            return fail(QStringLiteral("ts 必须是 ISO 时间字符串"));
        r.timestamp = QDateTime::fromString(stamp.toString(), Qt::ISODateWithMs);
        if (!r.timestamp.isValid())
            return fail(QStringLiteral("ts 不是有效的 ISO 时间"));
    }

    // 身份：缺字段 = 无轮次上下文；有字段必须完整且类型正确。
    const QJsonValue run = obj.value(QStringLiteral("runId"));
    const QJsonValue round = obj.value(QStringLiteral("roundId"));
    const bool hasRun = obj.contains(QStringLiteral("runId"));
    const bool hasRound = obj.contains(QStringLiteral("roundId"));
    if (hasRun != hasRound)
        return fail(QStringLiteral("轮次身份字段必须同时存在或同时缺失"));
    if (hasRun) {
        if (!run.isString() || run.toString().isEmpty())
            return fail(QStringLiteral("runId 必须是非空字符串"));
        if (!round.isDouble())
            return fail(QStringLiteral("roundId 必须是正整数"));
        bool integerOk = false;
        const double numericRound = round.toDouble();
        const qint64 signedRound = round.toInteger(-1);
        integerOk = signedRound > 0
            && numericRound == static_cast<double>(signedRound);
        if (!integerOk)
            return fail(QStringLiteral("roundId 必须是正整数"));
        r.runId = run.toString();
        r.roundId = static_cast<quint64>(signedRound);
    }
    if (!isValidRoundIdentity(r.runId, r.roundId))
        return fail(QStringLiteral("半套轮次身份"));

    *out = r;
    return true;
}

/// 「整轮汇总」记录的节点名（每轮一条，供报表按**轮**统计良率）。
///
/// 为什么需要它：检测结果默认是"每节点一条"且没有轮次标识，据此只能算出
/// **节点执行通过率**，算不出客户真正要看的**良率**。FlowExecutor 在轮末追加一条本标记的记录
/// （passed = 本轮无失败节点，value = "OK"/"NG"），报表据此按轮统计。每轮多一条记录
/// （与当轮其它记录同一个事务）开销可忽略。
inline const QString kRoundSummaryNodeName = QStringLiteral("(整轮汇总)");
