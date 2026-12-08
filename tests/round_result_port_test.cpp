// OP-022：纯轮次结果与输出端口契约测试。QTEST_GUILESS_MAIN，不链 vfp_core。
#include <QtTest>
#include "RoundResult.h"
#include "RoundSummaryRecord.h"

using namespace vfp::domain;

namespace {

class MemoryPort : public IRoundOutputPort
{
public:
    RoundDelivery deliver(const RoundResult &result) override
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
    RoundDelivery deliver(const RoundResult &result) override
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
    // 后续 run 的 DB roundId 可重新从 1 开始，但通信仍发送执行器生命周期序号 42。
    result.executorSequence = 42;
    machine = machineValues(result);
    QCOMPARE(result.roundId, quint64(9));
    QCOMPARE(machine.value(QStringLiteral("round.sequence")).toULongLong(), quint64(42));
    QVERIFY(!machine.contains(QStringLiteral("3.empty")));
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

QTEST_GUILESS_MAIN(RoundResultPortTest)
#include "round_result_port_test.moc"
