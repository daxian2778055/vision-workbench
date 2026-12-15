// OP-022：纯轮次结果与输出端口契约测试。QTEST_GUILESS_MAIN，不链 vfp_core。
#include <QtTest>
#include "RoundResult.h"
#include "RoundSummaryRecord.h"

using namespace vfp::domain;

namespace {

class MemoryPort : public IRoundOutputPort
{
public:
    RoundDelivery deliver(const RoundResult &result, const std::shared_ptr<FlowRunContext> &) override
    {
        seen.append(result);
        RoundDelivery d;
        d.accepted = true;
        d.runId = result.runId;
        d.roundId = result.roundId;
        return d;
    }
    QVector<RoundResult> seen;
};

class FakeFailPort : public IRoundOutputPort
{
public:
    explicit FakeFailPort(bool sendFailed, bool accepted = true)
        : m_sendFailed(sendFailed), m_accepted(accepted) {}
    RoundDelivery deliver(const RoundResult &result, const std::shared_ptr<FlowRunContext> &) override
    {
        RoundDelivery d;
        d.accepted = m_accepted;
        d.sendFailed = m_sendFailed;
        d.diagnostic = m_sendFailed ? QStringLiteral("sourceKey missing") : QString();
        d.runId = result.runId;
        d.roundId = result.roundId;
        return d;
    }
private:
    bool m_sendFailed = false;
    bool m_accepted = true;
};

class ThrowingPort final : public IRoundOutputPort
{
public:
    explicit ThrowingPort(bool unknown = false) : m_unknown(unknown) {}
    RoundDelivery deliver(const RoundResult &, const std::shared_ptr<FlowRunContext> &) override
    {
        if (m_unknown)
            throw 42;
        throw std::runtime_error("port offline");
    }
private:
    bool m_unknown = false;
};

class MismatchedReceiptPort final : public IRoundOutputPort
{
public:
    MismatchedReceiptPort(QString runId, quint64 roundId)
        : m_runId(runId), m_roundId(roundId) {}
    RoundDelivery deliver(const RoundResult &, const std::shared_ptr<FlowRunContext> &) override
    {
        RoundDelivery d;
        d.accepted = true;
        d.runId = m_runId;
        d.roundId = m_roundId;
        return d;
    }
private:
    QString m_runId;
    quint64 m_roundId = 0;
};

RoundResult w1Round(bool withValue)
{
    QHash<int, QVariantMap> modules;
    QVariantMap blob;
    if (withValue)
        blob.insert(QStringLiteral("maxBlobArea"), 12);
    modules.insert(3, blob);
    return makeRoundResult(QStringLiteral("R1"), 7, QStringLiteral("W1"), true, false,
                           QVariantMap(), modules);
}

}

class RoundResultPortTest : public QObject
{
    Q_OBJECT
private slots:
    void sameRoundReachesEveryPort();
    void missingValueNeverFallsBack();
    void sendFailureIsNotWorkpieceNg();
    void payloadAdapterKeepsOnlyRealRoundKeys();
    void summaryRecordUsesFinalPassedWithoutRewritingWorkpieceResult();
    void portExceptionsAndStaleReceiptsAreContained();
    void sendTokenIdentity();
    void localResultIgnoresReceiptIdentity();
};

void RoundResultPortTest::sameRoundReachesEveryPort()
{
    const RoundResult result = w1Round(true);
    QVector<std::shared_ptr<IRoundOutputPort>> ports{
        std::make_shared<MemoryPort>(), std::make_shared<MemoryPort>()};
    // 用实际对象做比对：ports 里两个端口各自收一份
    const auto summary = dispatchRound(result, ports);
    QVERIFY(summary.passed);
    QVERIFY(!summary.sendFailed);
    QCOMPARE(machineValues(result).value(QStringLiteral("3.maxBlobArea")).toInt(), 12);
    QCOMPARE(machineValues(result).value(QStringLiteral("round.sequence")).toULongLong(),
             quint64(7));

    const auto direct = dispatchRound(result, QVector<std::shared_ptr<IRoundOutputPort>>{
                                          std::make_shared<MemoryPort>()});
    QCOMPARE(direct.passed, summary.passed);
    QCOMPARE(machineValues(result).value(QStringLiteral("flow.name")).toString(),
             QStringLiteral("W1"));
}

void RoundResultPortTest::missingValueNeverFallsBack()
{
    const RoundResult first = w1Round(true);
    const RoundResult second = w1Round(false);
    QVERIFY(first.values.contains(QStringLiteral("3.maxBlobArea")));
    QVERIFY(!second.values.contains(QStringLiteral("3.maxBlobArea")));
    QVERIFY(!machineValues(second).contains(QStringLiteral("3.maxBlobArea")));
    QVERIFY(machineValues(second).value(QStringLiteral("round.algorithmPassed")).toBool());
}

void RoundResultPortTest::sendFailureIsNotWorkpieceNg()
{
    const RoundResult ok = w1Round(true);
    const RoundResult ng = makeRoundResult(QStringLiteral("R2"), 8, QStringLiteral("W1"),
                                           false, false, QVariantMap(), QHash<int, QVariantMap>());
    const auto good = dispatchRound(ok, QVector<std::shared_ptr<IRoundOutputPort>>{
                                        std::make_shared<MemoryPort>()});
    const auto workpieceNg = dispatchRound(ng, QVector<std::shared_ptr<IRoundOutputPort>>{
                                               std::make_shared<MemoryPort>()});
    const auto sendFailed = dispatchRound(ok, QVector<std::shared_ptr<IRoundOutputPort>>{
                                              std::make_shared<FakeFailPort>(true)});
    const auto both = dispatchRound(ng, QVector<std::shared_ptr<IRoundOutputPort>>{
                                        std::make_shared<FakeFailPort>(true)});

    QVERIFY(good.passed && !good.sendFailed);
    QVERIFY(!workpieceNg.passed && !workpieceNg.sendFailed);   // 工件 NG 不是发送失败
    QVERIFY(sendFailed.passed && sendFailed.sendFailed);       // 发送失败不是工件 NG
    QVERIFY(!both.passed && both.sendFailed);
}

void RoundResultPortTest::payloadAdapterKeepsOnlyRealRoundKeys()
{
    QVariantMap payload;
    payload.insert(QStringLiteral("3.maxBlobArea"), 12);
    payload.insert(QStringLiteral("3.empty"), QVariant());
    payload.insert(QStringLiteral("flow.name"), QStringLiteral("spoofed"));
    payload.insert(QStringLiteral("round.sequence"), 999);
    RoundResult result = makeRoundResultFromPayload(
        QStringLiteral("R3"), 9, QStringLiteral("W1"), true, false, payload);
    QCOMPARE(result.values.size(), 1);
    QCOMPARE(result.values.value(QStringLiteral("3.maxBlobArea")).toInt(), 12);
    QVariantMap machine = machineValues(result);
    QCOMPARE(machine.value(QStringLiteral("flow.name")).toString(), QStringLiteral("W1"));
    QCOMPARE(machine.value(QStringLiteral("round.sequence")).toULongLong(), quint64(9));
    QCOMPARE(machine.value(QStringLiteral("round.runId")).toString(), QStringLiteral("R3"));
    QCOMPARE(machine.value(QStringLiteral("round.roundId")).toULongLong(), quint64(9));
    // 后续 run 的 DB roundId 可重新从 1 开始，但通信仍发送执行器生命周期序号 42。
    result.executorSequence = 42;
    machine = machineValues(result);
    QCOMPARE(result.roundId, quint64(9));
    QCOMPARE(machine.value(QStringLiteral("round.sequence")).toULongLong(), quint64(42));
    QCOMPARE(machine.value(QStringLiteral("round.runId")).toString(), QStringLiteral("R3"));
    QVERIFY(!machine.contains(QStringLiteral("3.empty")));

    // 配置版本：payload 提供时搬运并按机器键发布，不进入普通 values；未提供时不伪造。
    QVariantMap versioned;
    versioned.insert(QStringLiteral("round.configurationVersion"),
                     QVariant::fromValue<quint64>(77));
    const RoundResult withVersion = makeRoundResultFromPayload(
        QStringLiteral("R4"), 10, QStringLiteral("W2"), true, false, versioned);
    QCOMPARE(withVersion.configurationVersion, quint64(77));
    QCOMPARE(machineValues(withVersion).value(QStringLiteral("round.configurationVersion"))
                 .toULongLong(), quint64(77));
    QVERIFY(!withVersion.values.contains(QStringLiteral("round.configurationVersion")));

    // 局部/手工结果没有轮次身份：不发布 round.runId/roundId，也不接受 payload 伪造。
    QVariantMap localPayload;
    localPayload.insert(QStringLiteral("round.runId"), QStringLiteral("spoof"));
    localPayload.insert(QStringLiteral("round.roundId"), 99);
    const RoundResult local = makeRoundResultFromPayload(
        QString(), 0, QStringLiteral("local"), true, false, localPayload);
    const QVariantMap localMachine = machineValues(local);
    QVERIFY(!localMachine.contains(QStringLiteral("round.runId")));
    QVERIFY(!localMachine.contains(QStringLiteral("round.roundId")));
    QVERIFY(!localMachine.contains(QStringLiteral("round.configurationVersion")));
}

void RoundResultPortTest::summaryRecordUsesFinalPassedWithoutRewritingWorkpieceResult()
{
    RoundResult result = w1Round(true);
    result.runId = QStringLiteral("W1#7");
    result.roundId = 7;
    result.finishedAt = QDateTime::fromString(QStringLiteral("2026-12-04T10:00:00Z"),
                                               Qt::ISODate);
    result.finalPassed = false;   // 例如自动上报未入队/异步发送失败
    const InspectionRecord record = roundSummaryRecord(result);
    QCOMPARE(record.flowName, QStringLiteral("W1"));
    QCOMPARE(record.nodeName, kRoundSummaryNodeName);
    QVERIFY(!record.passed);
    QCOMPARE(record.value, QStringLiteral("NG"));
    QCOMPARE(record.timestamp, result.finishedAt);
    QCOMPARE(record.runId, result.runId);
    QCOMPARE(record.roundId, result.roundId);
    QVERIFY(result.passed);   // 最终运行判定不得回写工件/算法结果

    result.finalPassed = true;
    const InspectionRecord accepted = roundSummaryRecord(result);
    QVERIFY(accepted.passed);
    QCOMPARE(accepted.value, QStringLiteral("OK"));
}

void RoundResultPortTest::portExceptionsAndStaleReceiptsAreContained()
{
    const RoundResult result = w1Round(true);

    auto afterStdException = std::make_shared<MemoryPort>();
    auto afterUnknownException = std::make_shared<MemoryPort>();
    const auto mixed = dispatchRound(result, {
        nullptr,
        std::make_shared<ThrowingPort>(),
        afterStdException,
        std::make_shared<ThrowingPort>(true),
        afterUnknownException,
    });
    QVERIFY(mixed.passed);                  // 工件判定不被输出异常改写
    QVERIFY(mixed.sendFailed);
    QCOMPARE(afterStdException->seen.size(), 1);
    QCOMPARE(afterUnknownException->seen.size(), 1);   // 异常后仍继续通知其它端口
    QCOMPARE(mixed.diagnostics.size(), 2);
    QVERIFY(mixed.diagnostics.at(0).contains(QStringLiteral("port offline")));
    QVERIFY(mixed.diagnostics.at(1).contains(QStringLiteral("未知异常")));

    const auto rejected = dispatchRound(result, {
        std::make_shared<FakeFailPort>(false, false)});
    QVERIFY(rejected.sendFailed);
    QCOMPARE(rejected.diagnostics.size(), 1);
    QVERIFY(rejected.diagnostics.first().contains(QStringLiteral("未接受")));

    const auto wrongRun = dispatchRound(result, {
        std::make_shared<MismatchedReceiptPort>(QStringLiteral("other-run"), 7)});
    QVERIFY(wrongRun.sendFailed);
    QCOMPARE(wrongRun.diagnostics.size(), 1);
    QVERIFY(wrongRun.diagnostics.first().contains(QStringLiteral("runId")));

    const auto wrongRound = dispatchRound(result, {
        std::make_shared<MismatchedReceiptPort>(result.runId, 8)});
    QVERIFY(wrongRound.sendFailed);
    QCOMPARE(wrongRound.diagnostics.size(), 1);
    QVERIFY(wrongRound.diagnostics.first().contains(QStringLiteral("roundId")));
}

void RoundResultPortTest::sendTokenIdentity()
{
    // 无轮次上下文的局部执行：不要求回执身份，也不得伪造身份。
    SendToken local;
    QVERIFY(!local.hasRoundIdentity());
    QVERIFY(local.acceptsReceipt(RoundDelivery{}));

    SendToken round;
    round.runId = QStringLiteral("run-1");
    round.roundId = 7;
    QVERIFY(round.hasRoundIdentity());

    RoundDelivery matching;
    matching.runId = round.runId;
    matching.roundId = round.roundId;
    QVERIFY(round.acceptsReceipt(matching));

    RoundDelivery wrongRun;
    wrongRun.runId = QStringLiteral("run-2");
    QVERIFY(!round.acceptsReceipt(wrongRun));
    RoundDelivery wrongRound;
    wrongRound.roundId = 8;
    QVERIFY(!round.acceptsReceipt(wrongRound));

    // 空回执不冒充错轮（与 dispatchRound 的“非零才校验”一致）。
    QVERIFY(round.acceptsReceipt(RoundDelivery{}));

    auto flow = std::make_shared<FlowRunContext>();
    flow->setRoundIdentity(QStringLiteral("current-run"), 3);
    const SendToken frozen = SendToken::forRequest(flow);
    QCOMPARE(frozen.flow, flow.get());
    QCOMPARE(frozen.runId, QStringLiteral("current-run"));
    QCOMPARE(frozen.roundId, quint64(3));

    SendToken explicitOld;
    explicitOld.runId = QStringLiteral("old-run");
    explicitOld.roundId = 1;
    const SendToken preserved = SendToken::forRequest(flow, explicitOld);
    QCOMPARE(preserved.flow, flow.get());
    QCOMPARE(preserved.runId, QStringLiteral("old-run"));
    QCOMPARE(preserved.roundId, quint64(1));

    SendToken explicitFlowOnly;
    explicitFlowOnly.flow = flow.get();
    const SendToken noFabrication = SendToken::forRequest(flow, explicitFlowOnly);
    QVERIFY(noFabrication.runId.isEmpty());
    QCOMPARE(noFabrication.roundId, quint64(0));
}

void RoundResultPortTest::localResultIgnoresReceiptIdentity()
{
    // 局部/手工结果没有轮次身份：回执里的 runId/roundId 无可比对期望，不得误报发送失败。
    RoundResult local;
    local.flowName = QStringLiteral("local");
    local.passed = true;
    const auto summary = dispatchRound(local,
        QVector<std::shared_ptr<IRoundOutputPort>>{
            std::make_shared<MismatchedReceiptPort>(QStringLiteral("other-run"), 99)});
    QVERIFY(summary.passed);
    QVERIFY(!summary.sendFailed);
    QVERIFY(summary.diagnostics.isEmpty());
}

QTEST_GUILESS_MAIN(RoundResultPortTest)
#include "round_result_port_test.moc"
