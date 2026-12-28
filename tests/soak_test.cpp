// 长稳（soak）测试 —— 对应 NFR2.4（长时间连续运行）/ NFR2.6（稳定性）前置验证。
//
// 做什么：连续模式下长时间跑一条**真实**链路（读盘 → HALCON 读图 → OpenCV 形态学/Blob →
//         公式计算 → 条件计数 → 延时），逐秒采样 FlowExecutor 的运行期统计（轮次/失败轮次/
//         进程句柄数/工作集），据此判断：
//           ① 是不是真在出轮（节拍没有停摆）；② 有没有失败轮次；
//           ③ 句柄/内存有没有**持续增长**（泄漏信号）。
//
// 与 perf_test 的分工：perf_test 测"编辑操作耗时随规模的变化"，本用例测"运行期是否越跑越差"。
// 与 integration_test 的统计用例分工：那里只跑 2 轮验证计数语义，这里跑长跑验证**增长趋势**。
//
// 时长与产物由环境变量控制（默认值面向 CI；现场 72h 长跑见 tools/soak.ps1）：
//   VFP_SOAK_SECONDS   运行秒数（默认 20）
//   VFP_SOAK_INTERVAL_MS 循环节拍（默认 0＝与出厂默认一致，不额外限速）。开放项 O-1 的
//                      多档基线（0/50/100ms 的轮/秒与 CPU 占用）由 tools/measure_loop_cadence.py
//                      逐档设置该变量后得出。
//   VFP_SOAK_PROGRESS  进度文件路径（逐秒追加一行，便于 tail -f 观察长跑；可空）
//   VFP_SOAK_REPORT    结果报告文件路径（结尾写入汇总与逐节点统计；可空）
//
// 门限设计：句柄/内存门限取**宽松值**（句柄 ≤ 500、工作集 ≤ 300 MB），目的是抓"持续增长"这种
// 量级明显的问题，而不是把正常波动判成失败；实际数值一律打印出来供人复核。
#include <QtTest/QtTest>
#include "FlowExecutorToken.h"
#include <QObject>
#include <QString>
#include <QPointF>
#include <QList>
#include <QFile>
#include <QTextStream>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QDir>
#include <QStringConverter>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#if defined(Q_OS_WIN)
#  include <windows.h>   // GetProcessTimes：进程累计 CPU 时间（O-1 节拍基线用）
#endif

#include "AppDatabase.h"
#include "FlowScene.h"
#include "FlowExecutor.h"
#include "FlowRuntimeStats.h"
#include "NodeBase.h"
#include "Port.h"
#include "PortConnectivity.h"
#include "OpencvUtil.h"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>

class SoakTest : public QObject
{
    Q_OBJECT
public:
    // QTest 默认 300000 ms 函数超时会把长跑 qFatal("Test function timed out")
    // 并以 0xC0000409 fail-fast 退出——看起来像产品崩溃，实际只是测试 watchdog。
    // 按 VFP_SOAK_SECONDS + 30min 余量放大；在 QTEST_MAIN 的 initMain 钩子里设置，
    // 比从外部进程继承环境变量可靠（2026-11-17 实测外部设置在两条路径上都无效）。
    static void initMain()
    {
        bool ok = false;
        const qint64 secs = qEnvironmentVariable("VFP_SOAK_SECONDS").toLongLong(&ok);
        if (ok && secs > 0)
            qputenv("QTEST_FUNCTION_TIMEOUT", QByteArray::number((secs + 1800) * 1000));
    }

private slots:
    void testContinuousSoak();
    void testPipelineBench();   // AG1：端到端流水线性能基线（只报数，不做绝对阈值判定）
};

namespace {

qint64 envSeconds()
{
    bool ok = false;
    const qint64 v = qEnvironmentVariable("VFP_SOAK_SECONDS").toLongLong(&ok);
    return (ok && v > 0) ? v : 20;
}

/// 循环节拍档位（O-1 基线用）。未设置或非法 ⇒ 0，即与出厂默认完全一致。
qint64 envIntervalMs()
{
    bool ok = false;
    const qint64 v = qEnvironmentVariable("VFP_SOAK_INTERVAL_MS").toLongLong(&ok);
    return (ok && v >= 0) ? v : 0;
}

/// 进程累计 CPU 时间（所有线程，user + kernel），单位 ms；取不到返回 -1。
/// 口径：进程级，含测试主线程的事件循环 ⇒ 数值是"这个进程烧了多少 CPU"，
/// 不是"执行线程单独烧了多少"。O-1 问的正是前者（满负荷空转的功耗上界）。
qint64 processCpuMs()
{
#if defined(Q_OS_WIN)
    FILETIME creation{}, exitTime{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user))
        return -1;
    const quint64 k = (quint64(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
    const quint64 u = (quint64(user.dwHighDateTime) << 32) | user.dwLowDateTime;
    return qint64((k + u) / 10000ULL);   // 100ns 刻度 → ms
#else
    return -1;
#endif
}

struct Sample {
    int sec = 0;
    quint64 rounds = 0;
    quint64 handles = 0;
    quint64 workingSet = 0;
    quint64 failedRounds = 0;
    qint64 cpuMs = 0;
};

struct FlowStep {
    NodeBase::NodeType category;
    const char *name;
    QPointF pos;
};

/// 基准节点名去掉尾部模块号（"读取图像 [3]" → "读取图像"）：模块号随测试顺序变化，
/// 多流程场景下各流程的模块号也不同，按节点名聚合才能跨流程/跨运行对比。
QString benchNodeBaseName(const QString &fullName)
{
    const int open = fullName.lastIndexOf(QStringLiteral(" ["));
    if (open > 0 && fullName.endsWith(QLatin1Char(']'))) {
        bool ok = false;
        fullName.mid(open + 2, fullName.size() - open - 3).toInt(&ok);
        if (ok)
            return fullName.left(open);
    }
    return fullName;
}

} // namespace

void SoakTest::testContinuousSoak()
{
    const int seconds = int(envSeconds());
    const QString progressPath = qEnvironmentVariable("VFP_SOAK_PROGRESS");
    const QString reportPath = qEnvironmentVariable("VFP_SOAK_REPORT");

    // ── 1. 造一张真实图片：每轮都要走"读盘 → HALCON 读图 → OpenCV 处理" ──
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString imgPath = tmp.filePath(QStringLiteral("soak.png"));
    {
        cv::Mat img(480, 640, CV_8UC1, cv::Scalar(30));
        cv::rectangle(img, cv::Rect(200, 150, 120, 90), cv::Scalar(220), cv::FILLED);
        cv::circle(img, cv::Point(420, 320), 40, cv::Scalar(180), cv::FILLED);
        cv::line(img, cv::Point(40, 440), cv::Point(600, 420), cv::Scalar(150), 3);
        QVERIFY2(cv::imwrite(imgPath.toStdString(), img), "造图失败");
    }

    // ── 2. 建流程（类别与展示名与注册表一致；连线用 PortConnectivity 找首个兼容端口，不靠猜类型）──
    FlowScene scene;
    auto execToken = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor &exec = *execToken->executor();
    exec.setFlowName(QStringLiteral("SoakContinuous"));
    exec.setFlowMode(FlowMode::Continuous);
    const qint64 intervalMs = envIntervalMs();
    exec.setLoopIntervalMs(int(intervalMs));  // 默认 0＝满速跑（与出厂默认一致）；非 0 用于 O-1 多档基线
    exec.setStatsLogIntervalMs(0);      // 关掉执行器自有日志，本轮由测试自己采样

    const QList<FlowStep> steps = {
        { NodeBase::IMAGE_ACQUISITION, "读取图像", QPointF(0, 0) },
        { NodeBase::IMAGE_PROCESSING,  "形态学",   QPointF(180, 0) },
        { NodeBase::IMAGE_PROCESSING,  "Blob分析", QPointF(360, 0) },
        { NodeBase::LOGIC,             "公式计算", QPointF(540, 0) },
        { NodeBase::LOGIC,             "条件计数", QPointF(720, 0) },
        { NodeBase::LOGIC,             "延时",     QPointF(900, 0) },
    };
    QList<NodeBase *> nodes;
    for (const FlowStep &s : steps) {
        NodeBase *n = scene.createNode(s.category, s.pos, QString::fromUtf8(s.name));
        QVERIFY2(n != nullptr, qPrintable(QStringLiteral("创建节点失败: %1").arg(QString::fromUtf8(s.name))));
        nodes.append(n);
    }
    nodes[0]->setParam(QStringLiteral("filePath"), imgPath);
    nodes[5]->setParam(QStringLiteral("delayMs"), 0);
    // W-2：公式计算的必填集 = 表达式引用到的 pN。默认表达式 "p0 + p1" 需要两路操作数，
    // 而下面的连线循环每对节点只建一条线 ⇒ p1 空载会（正确地）判失败并中断长跑。
    // 长稳压的是图像链路与内存，不是公式语义 ⇒ 改成单操作数表达式。
    nodes[3]->setParam(QStringLiteral("expression"), QStringLiteral("p0 * 2"));

    for (int i = 0; i + 1 < nodes.size(); ++i) {
        bool linked = false;
        for (Port *out : nodes[i]->outputPorts()) {
            for (Port *in : nodes[i + 1]->inputPorts()) {
                if (PortConnectivity::canConnectPorts(out, in) && scene.createConnection(out, in)) {
                    linked = true;
                    break;
                }
            }
            if (linked)
                break;
        }
        QVERIFY2(linked, qPrintable(QStringLiteral("无法建立 %1 -> %2 连线")
                                        .arg(nodes[i]->fullName(), nodes[i + 1]->fullName())));
    }

    exec.setFlowScene(&scene);
    exec.resetRuntimeStats();

    // ── 3. 起跑 + 逐秒采样 ──
    exec.startExecution();
    QTRY_VERIFY_WITH_TIMEOUT(exec.getState() == ExecutionState::Running, 5000);

    QFile progressFile;
    bool progressOk = false;
    if (!progressPath.isEmpty()) {
        progressOk = progressFile.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
    }
    QTextStream progressStream(&progressFile);

    QList<Sample> samples;
    QElapsedTimer timer;
    timer.start();
    const qint64 cpuAtStart = processCpuMs();
    int nextSampleSec = 1;
    while (timer.elapsed() < qint64(seconds) * 1000) {
        QTest::qWait(200);
        const int elapsedSec = int(timer.elapsed() / 1000);
        if (elapsedSec + 1 < nextSampleSec)
            continue;
        const FlowRuntimeStats s = exec.runtimeStats();
        Sample smp;
        smp.sec = nextSampleSec;
        smp.rounds = s.rounds;
        smp.handles = s.processHandleCount;
        smp.workingSet = s.processWorkingSetBytes;
        smp.failedRounds = s.failedRounds;
        smp.cpuMs = processCpuMs();
        samples.append(smp);

        const QString line =
            QStringLiteral("[%1s] 轮次=%2 失败轮次=%3 句柄=%4 工作集=%5 MB")
                .arg(smp.sec)
                .arg(smp.rounds)
                .arg(smp.failedRounds)
                .arg(smp.handles)
                .arg(smp.workingSet / (1024 * 1024));
        qInfo().noquote() << line;
        if (progressOk) {
            progressStream << line << '\n';
            progressStream.flush();     // 长跑时 tail -f 必须能立刻看到
        }
        ++nextSampleSec;
    }

    // ── 4. 停：长跑后必须能干净退出（线程回收也是长稳的一部分）──
    const qint64 windowMs = timer.elapsed();
    const qint64 cpuAtEnd = processCpuMs();
    exec.stopExecution();
    QVERIFY2(exec.wait(8000), "长跑后执行器线程未退出");
    const FlowRuntimeStats finalStats = exec.runtimeStats();
    exec.setFlowScene(nullptr);
    QCoreApplication::processEvents();

    // ── 5. 判定 ──
    QVERIFY2(samples.size() >= 3,
             qPrintable(QStringLiteral("采样点不足（%1 个），VFP_SOAK_SECONDS 太短").arg(samples.size())));
    // 基线必须避开预热期：首轮要懒初始化（实测首轮读图 ~1.9s，第 1 秒时轮次还是 0、句柄也还在涨），
    // 否则"预热分配"会被当成"泄漏增长"。预热长度取 1~5 秒（长跑固定 5 秒足够）。
    const int warmupSec = qMin(5, qMax(1, seconds / 4));
    int baseIdx = 0;
    for (int i = 0; i < samples.size(); ++i) {
        if (samples.at(i).sec >= warmupSec) {
            baseIdx = i;
            break;
        }
    }
    const Sample base = samples.at(baseIdx);
    const Sample last = samples.last();
    const qint64 handleGrowth = qint64(last.handles) - qint64(base.handles);
    const qint64 wsGrowthMB = (qint64(last.workingSet) - qint64(base.workingSet)) / (1024 * 1024);

    const QString summary =
        QStringLiteral("长稳 %1s：轮次 %2（%3 轮/秒，基线 %4 → 末次 %5）| 失败轮次 %6 | "
                       "句柄 %7 → %8（Δ%9，预热 %10s 后起算）| 工作集 %11 → %12 MB（Δ%13）")
            .arg(seconds)
            .arg(finalStats.rounds)
            .arg(double(finalStats.rounds) / double(qMax(1, seconds)), 0, 'f', 1)
            .arg(base.rounds).arg(last.rounds)
            .arg(finalStats.failedRounds)
            .arg(base.handles).arg(last.handles).arg(handleGrowth).arg(warmupSec)
            .arg(base.workingSet / (1024 * 1024)).arg(last.workingSet / (1024 * 1024)).arg(wsGrowthMB);
    qInfo().noquote() << summary;

    // ── 5b. 节拍/CPU 基线读数（开放项 O-1 的备料；口径见 tools/measure_loop_cadence.py）──
    const qint64 cpuUsedMs = (cpuAtStart >= 0 && cpuAtEnd >= 0) ? (cpuAtEnd - cpuAtStart) : -1;
    const double roundsPerS = double(finalStats.rounds) * 1000.0 / double(qMax<qint64>(1, windowMs));
    const double msPerRound = double(windowMs) / double(qMax<quint64>(1, finalStats.rounds));
    const double cpuMsPerRound = (cpuUsedMs >= 0)
                                     ? double(cpuUsedMs) / double(qMax<quint64>(1, finalStats.rounds))
                                     : -1.0;
    const double cpuCorePct = (cpuUsedMs >= 0)
                                  ? 100.0 * double(cpuUsedMs) / double(qMax<qint64>(1, windowMs))
                                  : -1.0;
    // 整行 ASCII：让测量脚本不必依赖控制台编码就能取到读数。
    qInfo().noquote()
        << QStringLiteral("CADENCE-BASELINE interval_ms=%1 window_ms=%2 rounds=%3 rounds_per_s=%4"
                          " ms_per_round=%5 cpu_ms=%6 cpu_ms_per_round=%7 cpu_core_pct=%8")
               .arg(intervalMs)
               .arg(windowMs)
               .arg(finalStats.rounds)
               .arg(roundsPerS, 0, 'f', 2)
               .arg(msPerRound, 0, 'f', 2)
               .arg(cpuUsedMs)
               .arg(cpuMsPerRound, 0, 'f', 3)
               .arg(cpuCorePct, 0, 'f', 1);

    QVERIFY2(cpuUsedMs > 0,
             qPrintable(QStringLiteral("进程 CPU 采样未推进（cpuAtStart=%1 cpuAtEnd=%2）"
                                        "⇒ GetProcessTimes 失效，读数不可用")
                            .arg(cpuAtStart).arg(cpuAtEnd)));
    QVERIFY2(!(finalStats.rounds > 0 && cpuMsPerRound <= 0.0),
             "有轮次但每轮 CPU 成本为 0 ⇒ 读数形同空转，不记作有效基线");
    if (intervalMs > 0) {
        // 档位生效判据取 8 成：一轮里除 msleep 外还有节拍外的耗时，但反过来"每轮间隔远小于
        // 设定档位"只能是节流没生效——这正是 O-1 关心的那一半（限速是否真的管得住空转）。
        QVERIFY2(msPerRound >= 0.8 * double(intervalMs),
                 qPrintable(QStringLiteral("设定节拍 %1ms 但实测每轮仅 %2ms ⇒ 节流未生效")
                                .arg(intervalMs).arg(msPerRound, 0, 'f', 2)));
    }

    if (!reportPath.isEmpty()) {
        QFile report(reportPath);
        if (report.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QTextStream rs(&report);
            rs << QStringLiteral("VisionFlowPlatform 长稳测试报告\n") << summary << '\n';
            rs << QStringLiteral("CADENCE-BASELINE interval_ms=%1 window_ms=%2 rounds=%3 rounds_per_s=%4"
                                 " ms_per_round=%5 cpu_ms=%6 cpu_ms_per_round=%7 cpu_core_pct=%8\n")
                      .arg(intervalMs).arg(windowMs).arg(finalStats.rounds)
                      .arg(roundsPerS, 0, 'f', 2).arg(msPerRound, 0, 'f', 2)
                      .arg(cpuUsedMs).arg(cpuMsPerRound, 0, 'f', 3).arg(cpuCorePct, 0, 'f', 1);
            // 逐秒序列：判断"预热一次性分配"还是"持续线性增长"全靠它（长跑复盘也用同一份数据）
            rs << QStringLiteral("逐秒序列（秒/轮次/句柄/工作集MB/失败轮次）:\n");
            for (const Sample &s : samples) {
                rs << QStringLiteral("  %1\t%2\t%3\t%4\t%5\n")
                          .arg(s.sec).arg(s.rounds).arg(s.handles)
                          .arg(s.workingSet / (1024 * 1024)).arg(s.failedRounds);
            }
            rs << QStringLiteral("逐节点（执行次数 / 失败 / 最大耗时 ms）:\n");
            for (NodeBase *n : nodes) {
                const NodeRuntimeStat st = finalStats.nodes.value(n->fullName());
                rs << QStringLiteral("  %1: %2 / %3 / %4\n")
                          .arg(n->fullName()).arg(st.executions).arg(st.failures).arg(st.maxMs);
            }
            rs.flush();
        }
    }

    // P0-2 复核：原判定只看末轮数 >=10，执行器第 10 轮后停摆也可绿（时长靠 timer 撑满）。
    // 逐样本断言 rounds 单调不减，且后段相对基线有显著增长——节拍没停摆才是长稳。
    QVERIFY2(samples.size() >= 10, "长稳采样点不足，无法判断节拍是否持续");
    const Sample &baseSmp = samples.at(baseIdx);
    const Sample &lastSmp = samples.last();
    for (int i = 1; i < samples.size(); ++i)
        QVERIFY2(samples.at(i).rounds >= samples.at(i - 1).rounds,
                 qPrintable(QStringLiteral("轮次在第 %1 个采样点倒退：可能重置或回填").arg(i)));
    const qint64 grewRounds = qint64(lastSmp.rounds) - qint64(baseSmp.rounds);
    const qint64 grewSec = lastSmp.sec - baseSmp.sec;
    QVERIFY2(grewSec <= 0 || grewRounds >= grewSec,
             qPrintable(QStringLiteral("后段只增长 %1 轮/%2 秒，节拍疑似停摆")
                            .arg(grewRounds).arg(grewSec)));

    QVERIFY2(finalStats.rounds >= 10,
             qPrintable(QStringLiteral("长跑期间只出了 %1 轮，节拍异常").arg(finalStats.rounds)));
    QVERIFY2(finalStats.failedRounds == 0,
             qPrintable(QStringLiteral("长跑出现 %1 个失败轮次").arg(finalStats.failedRounds)));
    QVERIFY2(handleGrowth <= 500,
             qPrintable(QStringLiteral("句柄增长 %1（基线 %2 → %3），疑似句柄泄漏")
                            .arg(handleGrowth).arg(base.handles).arg(last.handles)));
    QVERIFY2(wsGrowthMB <= 300,
             qPrintable(QStringLiteral("工作集增长 %1 MB（基线 %2 → %3 MB），疑似内存泄漏")
                            .arg(wsGrowthMB)
                            .arg(base.workingSet / (1024 * 1024))
                            .arg(last.workingSet / (1024 * 1024))));
    for (NodeBase *n : nodes) {
        const NodeRuntimeStat st = finalStats.nodes.value(n->fullName());
        QVERIFY2(st.executions > 0,
                 qPrintable(QStringLiteral("节点 %1 在长跑期间从未执行").arg(n->fullName())));
        QVERIFY2(st.failures == 0,
                 qPrintable(QStringLiteral("节点 %1 出现 %2 次失败；lastError=%3 moduleStatus=%4 aborted=%5")
                                .arg(n->fullName())
                                .arg(st.failures)
                                .arg(n->getParam(QStringLiteral("lastError")).toString(),
                                     n->getParam(QStringLiteral("moduleStatus")).toString())
                                .arg(n->executionAborted())));
    }
}

void SoakTest::testPipelineBench()
{
    // AG1：与 testContinuousSoak 同一条真实链路（读盘 → HALCON → OpenCV → 逻辑），
    // 但输出的是可冻结的绝对读数，供 tools/measure_pipeline_bench.py 做相对回归判定。
    // 这里只做结构性自检（必须有轮次、CPU 采样推进、失败轮为 0），不设机器相关的毫秒阈值。
    // WS-25：VFP_BENCH_SCENARIO 选场景（no_save 无存图 / save 存图 / multi_flow 多流程），
    // VFP_BENCH_FLOWS 指定并发流程数（multi_flow 默认 2，其余场景固定 1）。
    bool ok = false;
    int seconds = qEnvironmentVariable("VFP_BENCH_SECONDS").toInt(&ok);
    if (!ok || seconds <= 0)
        seconds = 8;
    const bool withDb = (qEnvironmentVariable("VFP_BENCH_DB") == QStringLiteral("1"));
    const QString reportPath = qEnvironmentVariable("VFP_BENCH_REPORT");
    // OP-070：分段画像默认关闭；VFP_BENCH_PHASES=1 时随基准窗口采集并输出 JSON。
    const bool withPhases = (qEnvironmentVariable("VFP_BENCH_PHASES") == QStringLiteral("1"));
    const QString phaseJsonPath = qEnvironmentVariable("VFP_BENCH_PHASE_JSON");
    // OP-070 全链路 5MP：VFP_BENCH_5MP=1 用 2448x2048 CV_8UC3 彩色图并在采集后加颜色转换节点。
    const bool fiveMp = (qEnvironmentVariable("VFP_BENCH_5MP") == QStringLiteral("1"));
    const QString fixtureName = fiveMp ? QStringLiteral("color_5mp") : QStringLiteral("gray_640x480");
    // OP-070 冷热态：默认预热 1000ms 测热态；VFP_BENCH_WARMUP_MS=0 表示从启动第一轮起采集冷态。
    bool warmupOk = false;
    const int envWarmupMs = qEnvironmentVariableIntValue("VFP_BENCH_WARMUP_MS", &warmupOk);
    const int warmupMs = (qEnvironmentVariableIsSet("VFP_BENCH_WARMUP_MS") && warmupOk)
                             ? qMax(0, envWarmupMs)
                             : 1000;
    const bool coldWindow = (warmupMs <= 0);
    // OP-070：VFP_BENCH_PLAN_DRIVEN=1 时开启计划模式，量出每轮 plan_compile 固定开销。
    const bool planDrivenBench =
        (qEnvironmentVariable("VFP_BENCH_PLAN_DRIVEN") == QStringLiteral("1"));
    // WS-25：场景与并发流程数。未知场景/非法流程数必须判红，不能静默退回无存图单流程。
    const QString scenario =
        qEnvironmentVariable("VFP_BENCH_SCENARIO", QStringLiteral("no_save")).trimmed();
    const bool knownScenario = (scenario == QStringLiteral("no_save")
                                || scenario == QStringLiteral("save")
                                || scenario == QStringLiteral("multi_flow"));
    QVERIFY2(knownScenario,
             qPrintable(QStringLiteral("未知基准场景 VFP_BENCH_SCENARIO=%1（支持 no_save/save/multi_flow）")
                            .arg(scenario)));
    const bool withSave = (scenario == QStringLiteral("save"));
    const bool multiFlow = (scenario == QStringLiteral("multi_flow"));
    int flows = multiFlow ? 2 : 1;
    if (qEnvironmentVariableIsSet("VFP_BENCH_FLOWS")) {
        bool flowsOk = false;
        const int envFlows = qEnvironmentVariableIntValue("VFP_BENCH_FLOWS", &flowsOk);
        QVERIFY2(flowsOk && envFlows >= 1 && envFlows <= 16,
                 qPrintable(QStringLiteral("VFP_BENCH_FLOWS 非法：%1（需 1~16 的整数）")
                                .arg(qEnvironmentVariable("VFP_BENCH_FLOWS"))));
        flows = envFlows;
    }
    QVERIFY2(multiFlow ? flows >= 2 : flows == 1,
             qPrintable(QStringLiteral("场景 %1 的流程数不合法：%2（multi_flow 需 ≥2，其余场景固定 1）")
                            .arg(scenario).arg(flows)));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    if (withDb)
        QVERIFY2(AppDatabase::instance()->initialize(tmp.filePath(QStringLiteral("bench.db"))),
                 "基准的数据库臂无法初始化");

    const QString imgPath = tmp.filePath(QStringLiteral("bench.png"));
    {
        if (fiveMp) {
            cv::Mat img(2048, 2448, CV_8UC3, cv::Scalar(30, 90, 180));
            cv::rectangle(img, cv::Rect(800, 600, 480, 360), cv::Scalar(220, 220, 220), cv::FILLED);
            cv::circle(img, cv::Point(1700, 1200), 160, cv::Scalar(64, 200, 128), cv::FILLED);
            QVERIFY2(cv::imwrite(imgPath.toStdString(), img), "造 5MP 彩色图失败");
        } else {
            cv::Mat img(480, 640, CV_8UC1, cv::Scalar(30));
            cv::rectangle(img, cv::Rect(200, 150, 120, 90), cv::Scalar(220), cv::FILLED);
            cv::circle(img, cv::Point(420, 320), 40, cv::Scalar(180), cv::FILLED);
            QVERIFY2(cv::imwrite(imgPath.toStdString(), img), "造图失败");
        }
    }
    const QString saveDir = tmp.filePath(QStringLiteral("captures"));

    struct BenchFlow {
        std::unique_ptr<FlowScene> scene;
        std::shared_ptr<FlowExecutorToken> token;
        FlowExecutor *exec = nullptr;
    };
    std::vector<BenchFlow> benchFlows;
    for (int fi = 0; fi < flows; ++fi) {
        BenchFlow bf;
        bf.scene.reset(new FlowScene());
        bf.token = FlowExecutorToken::create(new FlowExecutor());
        bf.exec = bf.token->executor();
        bf.exec->setFlowName(flows > 1 ? QStringLiteral("PipelineBench-%1").arg(fi + 1)
                                       : QStringLiteral("PipelineBench"));
        bf.exec->setFlowMode(FlowMode::Continuous);
        bf.exec->setLoopIntervalMs(0);
        bf.exec->setStatsLogIntervalMs(0);
        bf.exec->setPlanDrivenEnabled(planDrivenBench);

        QList<FlowStep> steps = {
            { NodeBase::IMAGE_ACQUISITION, "读取图像", QPointF(0, 0) },
            { NodeBase::IMAGE_PROCESSING,  "形态学",   QPointF(180, 0) },
            { NodeBase::IMAGE_PROCESSING,  "Blob分析", QPointF(360, 0) },
            { NodeBase::LOGIC,             "公式计算", QPointF(540, 0) },
            { NodeBase::LOGIC,             "条件计数", QPointF(720, 0) },
            { NodeBase::LOGIC,             "延时",     QPointF(900, 0) },
        };
        if (fiveMp) {
            // 三通道输入经颜色转换 → 灰度，再进入既有形态学/Blob 链，覆盖真实全链路转换。
            steps.insert(1, { NodeBase::IMAGE_PROCESSING, "颜色转换", QPointF(180, 0) });
            for (int i = 2; i < steps.size(); ++i)
                steps[i].pos = QPointF(180.0 * i, 0);
        }
        if (withSave) {
            // 存图场景：在形态学之后插入「输出图像」，处理后的图落盘后再继续下游分析。
            int insertAt = -1;
            for (int i = 0; i < steps.size(); ++i) {
                if (QString::fromUtf8(steps[i].name) == QStringLiteral("形态学")) {
                    insertAt = i + 1;
                    break;
                }
            }
            QVERIFY2(insertAt > 0, "存图场景未找到形态学节点");
            steps.insert(insertAt, { NodeBase::IMAGE_ACQUISITION, "输出图像", QPointF(180.0 * insertAt, 0) });
            for (int i = insertAt + 1; i < steps.size(); ++i)
                steps[i].pos = QPointF(180.0 * i, 0);
        }
        QList<NodeBase *> nodes;
        for (const FlowStep &s : steps) {
            NodeBase *n = bf.scene->createNode(s.category, s.pos, QString::fromUtf8(s.name));
            QVERIFY2(n != nullptr, qPrintable(QStringLiteral("创建节点失败: %1").arg(QString::fromUtf8(s.name))));
            nodes.append(n);
        }
        nodes[0]->setParam(QStringLiteral("filePath"), imgPath);
        nodes.last()->setParam(QStringLiteral("delayMs"), 0);
        nodes[nodes.size() - 3]->setParam(QStringLiteral("expression"), QStringLiteral("p0 * 2"));
        if (withSave) {
            NodeBase *saveNode = nullptr;
            for (NodeBase *n : nodes) {
                if (n->name() == QStringLiteral("输出图像")) {
                    saveNode = n;
                    break;
                }
            }
            QVERIFY2(saveNode != nullptr, "存图场景未找到输出图像节点");
            saveNode->setParam(QStringLiteral("saveDir"), saveDir);
            saveNode->setParam(QStringLiteral("namePattern"), QStringLiteral("bench_%n"));
            saveNode->setParam(QStringLiteral("saveEnable"), true);
            saveNode->setParam(QStringLiteral("minFreeGB"), 0.0);
            saveNode->setParam(QStringLiteral("maxSaveDays"), 0);
        }
        // 计划模式编译依赖 vfpNodeTypeId；测试夹具直接按分类建节点时补齐（生产注册表建节点已写入）。
        for (NodeBase *n : nodes) {
            if (n && n->property("vfpNodeTypeId").toString().isEmpty())
                n->setProperty("vfpNodeTypeId", QString::fromLatin1(n->metaObject()->className()));
        }
        for (int i = 0; i + 1 < nodes.size(); ++i) {
            bool linked = false;
            for (Port *out : nodes[i]->outputPorts()) {
                for (Port *in : nodes[i + 1]->inputPorts()) {
                    if (PortConnectivity::canConnectPorts(out, in) && bf.scene->createConnection(out, in)) {
                        linked = true;
                        break;
                    }
                }
                if (linked)
                    break;
            }
            QVERIFY2(linked, qPrintable(QStringLiteral("无法建立 %1 -> %2 连线")
                                             .arg(nodes[i]->fullName(), nodes[i + 1]->fullName())));
        }
        bf.exec->setFlowScene(bf.scene.get());
        // 热态：画像在预热后开启，使 phase 样本与 s1-s0 的基准窗口严格同窗。
        // 冷态：从启动第一轮起开启画像，首轮懒初始化/读图也计入样本与窗口。
        bf.exec->setPhaseProfilingEnabled(withPhases && coldWindow);
        bf.exec->setRoundProfilingEnabled(coldWindow);
        benchFlows.push_back(std::move(bf));
    }

    OpencvUtil::resetConversionPhaseProfile();
    OpencvUtil::setConversionProfilingEnabled(withPhases && coldWindow);
    for (BenchFlow &bf : benchFlows)
        bf.exec->resetRuntimeStats();
    QElapsedTimer timer;
    qint64 cpu0 = -1;
    if (coldWindow) {
        cpu0 = processCpuMs();
        timer.start();
    }
    for (BenchFlow &bf : benchFlows)
        bf.exec->startExecution();
    for (BenchFlow &bf : benchFlows)
        QTRY_VERIFY_WITH_TIMEOUT(bf.exec->getState() == ExecutionState::Running, 5000);
    if (!coldWindow) {
        QTest::qWait(warmupMs);   // 预热：首轮读图/懒初始化不进基线
        for (BenchFlow &bf : benchFlows) {
            bf.exec->setPhaseProfilingEnabled(withPhases);
            bf.exec->setRoundProfilingEnabled(true);
        }
        // OP-070：同一窗口采集 ImageFrame↔Mat 转换画像（默认关闭，关闭时零业务影响）。
        OpencvUtil::resetConversionPhaseProfile();
        OpencvUtil::setConversionProfilingEnabled(withPhases);
        cpu0 = processCpuMs();
        timer.start();
    }
    QList<FlowRuntimeStats> s0List;
    for (BenchFlow &bf : benchFlows)
        s0List.append(coldWindow ? FlowRuntimeStats() : bf.exec->runtimeStats());
    while (timer.elapsed() < qint64(seconds) * 1000)
        QTest::qWait(100);
    const qint64 windowMs = timer.elapsed();
    QList<FlowRuntimeStats> s1List;
    for (BenchFlow &bf : benchFlows)
        s1List.append(bf.exec->runtimeStats());
    const qint64 cpu1 = processCpuMs();

    for (BenchFlow &bf : benchFlows)
        bf.exec->stopExecution();
    for (BenchFlow &bf : benchFlows)
        QVERIFY2(bf.exec->wait(8000), "基准结束后执行器线程未退出");
    for (BenchFlow &bf : benchFlows)
        bf.exec->setFlowScene(nullptr);
    QCoreApplication::processEvents();

    // 多流程：轮次/轮耗时/失败轮/节点耗时按流程求和，节点按去掉模块号的名字聚合；
    // 阶段画像合并各流程样本（转换画像本身是进程级全局，已覆盖全部流程）。
    quint64 rounds = 0;
    qint64 roundMs = 0;
    quint64 failed = 0;
    QHash<QString, NodeRuntimeStat> nodeAgg;
    QHash<QString, PhaseProfile> phaseAgg;
    for (int fi = 0; fi < benchFlows.size(); ++fi) {
        const FlowRuntimeStats &a = s0List.at(fi);
        const FlowRuntimeStats &b = s1List.at(fi);
        rounds += b.rounds - a.rounds;
        roundMs += qint64(b.totalRoundMs - a.totalRoundMs);
        failed += b.failedRounds - a.failedRounds;
        for (auto it = b.nodes.constBegin(); it != b.nodes.constEnd(); ++it) {
            const NodeRuntimeStat before = a.nodes.value(it.key());
            const NodeRuntimeStat &after = it.value();
            NodeRuntimeStat &agg = nodeAgg[benchNodeBaseName(it.key())];
            agg.executions += after.executions - before.executions;
            agg.failures += after.failures - before.failures;
            agg.skipped += after.skipped - before.skipped;
            agg.totalMs += after.totalMs - before.totalMs;
            agg.maxMs = qMax(agg.maxMs, after.maxMs);
        }
        if (withPhases) {
            for (auto it = b.phases.constBegin(); it != b.phases.constEnd(); ++it) {
                const PhaseProfile &after = it.value();
                const PhaseProfile before = a.phases.value(it.key());
                PhaseProfile &agg = phaseAgg[it.key()];
                if (agg.phase.isEmpty())
                    agg.phase = it.key();
                agg.calls += after.calls - before.calls;
                agg.totalUs += after.totalUs - before.totalUs;
                agg.maxUs = qMax(agg.maxUs, after.maxUs);
                agg.samplesTruncated = agg.samplesTruncated || after.samplesTruncated;
                const int beforeCount = before.samplesUs.size();
                if (after.samplesUs.size() > beforeCount)
                    agg.samplesUs += after.samplesUs.mid(beforeCount);
            }
        }
    }
    const FlowRuntimeStats &s1 = s1List.last();
    const qint64 cpuUsed = (cpu0 >= 0 && cpu1 >= 0) ? (cpu1 - cpu0) : -1;
    const double roundsPerS = double(rounds) * 1000.0 / double(qMax<qint64>(1, windowMs));
    const double msPerRound = double(roundMs) / double(qMax<quint64>(1, rounds));
    const double cpuPerRound = (cpuUsed >= 0) ? double(cpuUsed) / double(qMax<quint64>(1, rounds)) : -1.0;
    const double cpuPct = (cpuUsed >= 0) ? 100.0 * double(cpuUsed) / double(qMax<qint64>(1, windowMs)) : -1.0;

    const QString line =
        QStringLiteral("BENCH-RESULT db=%1 seconds=%2 window_ms=%3 rounds=%4 failed=%5 "
                       "rounds_per_s=%6 ms_per_round=%7 cpu_ms=%8 cpu_ms_per_round=%9 cpu_core_pct=%10 "
                       "handles=%11 working_set_mb=%12 scenario=%13 flows=%14")
            .arg(withDb ? 1 : 0).arg(seconds).arg(windowMs).arg(rounds).arg(failed)
            .arg(roundsPerS, 0, 'f', 2).arg(msPerRound, 0, 'f', 3)
            .arg(cpuUsed).arg(cpuPerRound, 0, 'f', 3).arg(cpuPct, 0, 'f', 1)
            .arg(s1.processHandleCount).arg(s1.processWorkingSetBytes / (1024 * 1024))
            .arg(scenario).arg(flows);
    qInfo().noquote() << line;
    // 各算子平均耗时：判断一轮的时间花在算法、解码还是框架上。
    QStringList nodeLines;
    QStringList nodeNames = nodeAgg.keys();
    nodeNames.sort();
    for (const QString &name : nodeNames) {
        const NodeRuntimeStat &st = nodeAgg.value(name);
        if (st.executions == 0)
            continue;
        const QString nodeLine = QStringLiteral("BENCH-NODE name=%1 runs=%2 mean_ms=%3 max_ms=%4")
                                     .arg(name).arg(st.executions)
                                     .arg(double(st.totalMs) / double(st.executions), 0, 'f', 2)
                                     .arg(st.maxMs);
        nodeLines.append(nodeLine);
        qInfo().noquote() << nodeLine;
    }
    // WS-23：节拍波动——窗口内每轮耗时样本（跨流程合并）的 p50/p95/p99/max 与均值/标准差，
    // 以及各流程轮次（多流程是否均衡）。样本只在显式开启时记录（setRoundProfilingEnabled）。
    QVector<qint64> roundSamples;
    QStringList flowRoundTexts;
    for (int fi = 0; fi < benchFlows.size(); ++fi) {
        const FlowRuntimeStats &a = s0List.at(fi);
        const FlowRuntimeStats &b = s1List.at(fi);
        const int beforeCount = a.roundMsSamples.size();
        if (b.roundMsSamples.size() > beforeCount)
            roundSamples += b.roundMsSamples.mid(beforeCount);
        flowRoundTexts << QString::number(b.rounds - a.rounds);
    }
    qint64 cadenceP50 = 0, cadenceP95 = 0, cadenceP99 = 0, cadenceMax = 0;
    double cadenceMean = 0.0, cadenceStd = 0.0;
    if (!roundSamples.isEmpty()) {
        QVector<qint64> sorted = roundSamples;
        std::sort(sorted.begin(), sorted.end());
        const int count = sorted.size();
        const auto nearestRank = [count, &sorted](double ratio) -> qint64 {
            int rank = static_cast<int>(std::ceil(ratio * count));
            rank = qBound(1, rank, count);
            return sorted.at(rank - 1);
        };
        cadenceP50 = nearestRank(0.50);
        cadenceP95 = nearestRank(0.95);
        cadenceP99 = nearestRank(0.99);
        cadenceMax = sorted.last();
        double sum = 0.0;
        for (qint64 v : roundSamples)
            sum += double(v);
        cadenceMean = sum / double(count);
        double sq = 0.0;
        for (qint64 v : roundSamples) {
            const double d = double(v) - cadenceMean;
            sq += d * d;
        }
        cadenceStd = std::sqrt(sq / double(count));
    }
    const QString cadenceLine =
        QStringLiteral("BENCH-CADENCE samples=%1 p50_ms=%2 p95_ms=%3 p99_ms=%4 max_ms=%5 "
                       "mean_ms=%6 std_ms=%7 flows_rounds=%8")
            .arg(roundSamples.size())
            .arg(cadenceP50).arg(cadenceP95).arg(cadenceP99).arg(cadenceMax)
            .arg(cadenceMean, 0, 'f', 3).arg(cadenceStd, 0, 'f', 3)
            .arg(flowRoundTexts.join(QLatin1Char('/')));
    qInfo().noquote() << cadenceLine;

    // OP-070：夹具标识独立成行，脚本据此确认二进制确实跑了请求的夹具，
    // 缺行或值不符都判红，不能把旧二进制/退化夹具的读数记到新夹具上。
    const QString fixtureLine = QStringLiteral("BENCH-FIXTURE fixture=%1").arg(fixtureName);
    qInfo().noquote() << fixtureLine;
    // WS-25：场景与流程数同样独立成行，脚本核对请求场景，避免把无存图读数记到存图/多流程上。
    const QString scenarioLine = QStringLiteral("BENCH-SCENARIO scenario=%1 flows=%2")
                                     .arg(scenario).arg(flows);
    qInfo().noquote() << scenarioLine;
    if (!reportPath.isEmpty()) {
        QFile f(reportPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            // 报告文件按 UTF-8 写入（QTest 的 stdout 在 Windows 走本地代码页，中文节点名会乱码），
            // 脚本优先从报告文件解析 BENCH-NODE。
            QTextStream out(&f);
            out.setEncoding(QStringConverter::Utf8);
            out << line << '\n' << fixtureLine << '\n' << scenarioLine << '\n'
                << cadenceLine << '\n';
            for (const QString &nodeLine : nodeLines)
                out << nodeLine << '\n';
        }
    }

    if (withPhases) {
        QJsonArray phaseArray;
        QStringList keys = phaseAgg.keys();
        keys.sort();
        for (const QString &key : keys)
            phaseArray.append(phaseProfileToJson(summarizePhaseProfile(phaseAgg.value(key))));
        OpencvUtil::setConversionProfilingEnabled(false);
        PhaseProfileSummary conversion =
            summarizePhaseProfile(OpencvUtil::conversionPhaseProfile());
        conversion.phase = QStringLiteral("image_convert");
        phaseArray.append(phaseProfileToJson(conversion));
        // OP-070 细分：转换方向分别成段（to_mat/from_mat），键固定 ASCII 便于脚本跨版本解析。
        const QHash<QString, PhaseProfile> directions = OpencvUtil::conversionDirectionProfiles();
        const QList<QPair<QString, QString>> directionKeys = {
            { QStringLiteral("image_to_mat"), QStringLiteral("image_convert_to_mat") },
            { QStringLiteral("mat_to_image"), QStringLiteral("image_convert_from_mat") },
        };
        for (const auto &pair : directionKeys) {
            PhaseProfileSummary direction = summarizePhaseProfile(directions.value(pair.first));
            direction.phase = pair.second;
            phaseArray.append(phaseProfileToJson(direction));
        }
        // OP-070 分配/复制细项：阶段耗时进入 phases，逻辑分配/字节核算单独放在
        // conversion_copy 对象中（与阶段键同名），供基准脚本和 JSON 直接复核。
        const QHash<QString, PhaseProfile> copyProfiles = OpencvUtil::conversionCopyProfiles();
        const QHash<QString, OpencvUtil::ConversionCopyAccounting> copyAccounting =
            OpencvUtil::conversionCopyAccounting();
        // WS-20：只读算子走零拷贝视图（image_to_mat_view），基准链不应再有整图深拷贝
        // （image_to_mat_copy 恒 0）；视图调用次数证明画像已开启且节点确实走视图。
        const QStringList copyKeys = {
            QStringLiteral("image_to_mat_copy"),
            QStringLiteral("image_to_mat_view"),
        };
        QJsonObject copyAccountingJson;
        for (const QString &key : copyKeys) {
            PhaseProfileSummary copySummary = summarizePhaseProfile(copyProfiles.value(key));
            copySummary.phase = key;
            phaseArray.append(phaseProfileToJson(copySummary));

            const OpencvUtil::ConversionCopyAccounting accounting = copyAccounting.value(key);
            QJsonObject accountingJson;
            accountingJson.insert(QStringLiteral("allocations"), qint64(accounting.allocations));
            accountingJson.insert(QStringLiteral("allocated_bytes"), qint64(accounting.allocatedBytes));
            accountingJson.insert(QStringLiteral("copied_bytes"), qint64(accounting.copiedBytes));
            accountingJson.insert(QStringLiteral("calls"), qint64(accounting.calls));
            copyAccountingJson.insert(key, accountingJson);
        }
        QJsonObject root;
        root.insert(QStringLiteral("schema"), QStringLiteral("vfp-phase-profile-v1"));
        root.insert(QStringLiteral("db"), withDb ? 1 : 0);
        root.insert(QStringLiteral("plan_driven"), planDrivenBench ? 1 : 0);
        root.insert(QStringLiteral("fixture"), fixtureName);
        root.insert(QStringLiteral("scenario"), scenario);
        root.insert(QStringLiteral("flows"), flows);
        root.insert(QStringLiteral("seconds"), seconds);
        root.insert(QStringLiteral("warmup_ms"), warmupMs);
        root.insert(QStringLiteral("window_ms"), windowMs);
        root.insert(QStringLiteral("rounds"), qint64(rounds));
        root.insert(QStringLiteral("ms_per_round"), msPerRound);
        root.insert(QStringLiteral("phases"), phaseArray);
        root.insert(QStringLiteral("conversion_copy"), copyAccountingJson);
        // 结构锁（复核最终写入 root 的内容，而不是本地构造对象的自证）：
        // ① 拷贝阶段键必须同时出现在 phases 与 conversion_copy 里；
        // ② 每个核算对象必须带三个数值字段，避免脚本/看板拿到缺字段的旧 schema 后把“未采集”误读成 0；
        // ③ 该链路每轮必然发生 ImageFrame→Mat 深拷贝（Mat→ImageFrame 只转移引用，不拷贝）：allocations/copied_bytes
        //    必须为正，否则是转换画像未开启或阶段键漂移，不能静默当成“本轮没有分配”。
        QSet<QString> emittedPhaseNames;
        for (const QJsonValue &entry : phaseArray)
            emittedPhaseNames.insert(entry.toObject().value(QStringLiteral("phase")).toString());
        const QJsonObject rootCopy = root.value(QStringLiteral("conversion_copy")).toObject();
        QSet<QString> rootCopyKeys;
        for (const QString &key : rootCopy.keys())
            rootCopyKeys.insert(key);
        QSet<QString> expectedCopyKeys;
        for (const QString &key : copyKeys)
            expectedCopyKeys.insert(key);
        QVERIFY2(rootCopyKeys == expectedCopyKeys,
                 qPrintable(QStringLiteral("conversion_copy 键集合不符：%1")
                                .arg(QStringList(rootCopyKeys.values()).join(QStringLiteral(",")))));
        for (const QString &key : copyKeys) {
            QVERIFY2(emittedPhaseNames.contains(key),
                     qPrintable(QStringLiteral("phases 缺少 copy 阶段 %1").arg(key)));
            const QJsonObject accountingJson = rootCopy.value(key).toObject();
            QVERIFY2(accountingJson.value(QStringLiteral("allocations")).isDouble(),
                     qPrintable(QStringLiteral("conversion_copy.%1.allocations 缺失").arg(key)));
            QVERIFY2(accountingJson.value(QStringLiteral("allocated_bytes")).isDouble(),
                     qPrintable(QStringLiteral("conversion_copy.%1.allocated_bytes 缺失").arg(key)));
            QVERIFY2(accountingJson.value(QStringLiteral("copied_bytes")).isDouble(),
                     qPrintable(QStringLiteral("conversion_copy.%1.copied_bytes 缺失").arg(key)));
        }
        const OpencvUtil::ConversionCopyAccounting matCopy =
            copyAccounting.value(QStringLiteral("image_to_mat_copy"));
        const OpencvUtil::ConversionCopyAccounting matView =
            copyAccounting.value(QStringLiteral("image_to_mat_view"));
        QVERIFY2(matCopy.allocations == 0 && matCopy.copiedBytes == 0,
                 qPrintable(QStringLiteral("WS-20：只读基准链不应有整图深拷贝（allocations=%1 copied=%2）")
                                .arg(matCopy.allocations).arg(matCopy.copiedBytes)));
        QVERIFY2(matView.calls >= quint64(rounds),
                 qPrintable(QStringLiteral("WS-20：只读视图调用次数不足（view=%1 rounds=%2）："
                                           "转换画像未开启或节点未走 imageToMatView")
                                .arg(matView.calls).arg(rounds)));
        QVERIFY2(root.value(QStringLiteral("fixture")).toString() == fixtureName,
                 "phase JSON fixture 与本次基准夹具不一致");
        QVERIFY2(root.value(QStringLiteral("scenario")).toString() == scenario,
                 "phase JSON scenario 与本次基准场景不一致");
        QVERIFY2(root.value(QStringLiteral("flows")).toInt() == flows,
                 "phase JSON flows 与本次并发流程数不一致");
        if (fiveMp) {
            // WS-20：5MP 链同样全只读（颜色转换→形态学→Blob→输出图像都走视图），
            // 不再有整图深拷贝；视图调用次数至少覆盖每轮一次。
            QVERIFY2(matCopy.allocations == 0,
                     qPrintable(QStringLiteral("5MP 只读链出现整图深拷贝：allocations=%1")
                                    .arg(matCopy.allocations)));
            QVERIFY2(matView.calls >= quint64(rounds),
                     qPrintable(QStringLiteral("5MP 只读视图调用次数不足：view=%1 rounds=%2")
                                    .arg(matView.calls).arg(rounds)));
        }
        const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
        if (!phaseJsonPath.isEmpty()) {
            QFile f(phaseJsonPath);
            QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate),
                     qPrintable(QStringLiteral("无法写分段画像: %1").arg(phaseJsonPath)));
            QVERIFY2(f.write(bytes) == bytes.size(), "分段画像写入不完整");
        }
        qInfo().noquote() << QStringLiteral("BENCH-PHASES %1")
                                 .arg(QString::fromUtf8(QJsonDocument(phaseArray).toJson(QJsonDocument::Compact)));
    }

    QVERIFY2(rounds >= 3,
             qPrintable(QStringLiteral("基准窗口内轮次过少：%1；计划诊断=%2")
                            .arg(rounds).arg(benchFlows.front().exec->lastPlanDiagnostic())));
    QVERIFY2(failed == 0, qPrintable(QStringLiteral("基准窗口内出现失败轮：%1").arg(failed)));
    QVERIFY2(cpuUsed > 0 && cpuPerRound > 0, "CPU 采样未推进，读数不可用");
    if (withSave) {
        const QStringList saved = QDir(saveDir).entryList(QDir::Files);
        QVERIFY2(quint64(saved.size()) >= rounds,
                 qPrintable(QStringLiteral("存图场景落盘数量不足：%1 < 轮次 %2")
                                .arg(saved.size()).arg(rounds)));
    }
}

QTEST_MAIN(SoakTest)
#include "soak_test.moc"
