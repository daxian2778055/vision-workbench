#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include "InspectionRecord.h"

struct AlarmRecord;

/// 数据库写队列（WS-19）：检测记录批次与报警从检测线程移到后台线程写库。
///
/// 口径（计划第 6 节原则 2/3）：
///  · 记录批次：轮末入队即返回，检测线程不等 SQLite；后台线程把队列里已到的多轮批次
///    合并成一次事务写库（空闲时合并），失败重试 3 次后落 JSONL 兜底并报错。
///  · 报警：入队后由后台线程批量写 alarms 表；写失败落 alarm-spill.jsonl 并报错。
///  · 队列满：记录批次入队返回 false，由调用方立即落 JSONL 兜底并报错；
///    报警入队返回 false，由调用方退回同步写（写失败再兜底），都不静默丢。
///  · flush(timeoutMs)：停止/退出时等待队列清空；超时返回剩余条数，由调用方报错。
///  · 进程退出兜底 spillRemaining()：把队列里尚未写出的内容落 JSONL，不静默丢。
class DbWriteQueue : public QObject
{
    Q_OBJECT
public:
    static DbWriteQueue *instance();

    /// 入队一批检测记录（同一轮或单条失败记录）；队列满返回 false。
    bool enqueueRecords(const QList<InspectionRecord> &records);
    /// 入队一条报警；队列满返回 false。
    bool enqueueAlarm(const QString &module, const QString &level, const QString &message);
    /// 等待队列清空（含正在写的一批）；返回超时后仍未完成的记录+报警条数。
    int flush(int timeoutMs);
    /// 当前待写条数（记录 + 报警，不含正在写的一批）
    int pendingCount() const;
    QString lastError() const;
    /// 进程退出兜底：把队列里尚未写出的批次/报警（含正在写的一批）落 JSONL（不等待后台线程）。
    /// 返回未能兜底的条数（0 表示队列为空或全部已落盘）。
    int spillRemaining();

    using RecordWriter = std::function<bool(const QList<InspectionRecord> &, QString *)>;
    using AlarmWriter = std::function<bool(const QList<AlarmRecord> &, QString *)>;
    /// 测试注入：替换写库函数（默认 AppDatabase::saveInspectionResults / addAlarms）。
    void setWritersForTest(RecordWriter records, AlarmWriter alarms);
    /// 测试注入：调整上限（默认 kDefaultMaxPendingRecords / kDefaultMaxPendingAlarms）。
    void setLimitsForTest(int maxRecords, int maxAlarms);
    /// 测试注入：暂停/恢复后台线程取任务（构造队列满与合并场景）。
    void setPausedForTest(bool paused);
    /// 测试观测：后台实际写库调用次数（合并后一次事务算一次）与合并的批次数。
    int writeCallsForTest() const;
    int mergedBatchesForTest() const;
    void resetStatsForTest();

    static constexpr int kDefaultMaxPendingRecords = 50000;
    static constexpr int kDefaultMaxPendingAlarms = 5000;
    static constexpr int kMaxMergeRecords = 20000;

signals:
    /// 后台写库/兜底失败（在后台线程发出；接收方按队列连接处理）。
    void writeFailed(const QString &message);

private:
    DbWriteQueue();
    void workerLoop();
    void reportFailure(const QString &message);

    mutable std::mutex m_mutex;
    std::condition_variable m_wakeCv;
    std::condition_variable m_doneCv;
    std::deque<QList<InspectionRecord>> m_recordBatches;
    struct AlarmJob {
        QString module;
        QString level;
        QString message;
    };
    std::deque<AlarmJob> m_alarms;
    int m_pendingRecords = 0;
    int m_activeRecords = 0;
    int m_activeAlarms = 0;
    QList<InspectionRecord> m_activeRecordBatch;   ///< 正在写的一批（退出兜底用）
    QList<AlarmRecord> m_activeAlarmBatch;
    bool m_active = false;
    bool m_paused = false;
    int m_maxRecords = kDefaultMaxPendingRecords;
    int m_maxAlarms = kDefaultMaxPendingAlarms;
    QString m_lastError;
    RecordWriter m_recordWriter;
    AlarmWriter m_alarmWriter;
    int m_writeCalls = 0;
    int m_mergedBatches = 0;
    std::thread m_thread;
};
