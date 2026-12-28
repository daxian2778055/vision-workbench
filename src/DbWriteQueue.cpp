#include "DbWriteQueue.h"
#include "AppDatabase.h"
#include "InspectionSpill.h"

#include <QDateTime>
#include <QDebug>
#include <QThread>

namespace {

/// 默认记录写库：与旧同步路径同口径——3 次尝试（间隔 50/150ms）后放弃，由调用方兜底。
bool defaultWriteRecords(const QList<InspectionRecord> &records, QString *error)
{
    bool saved = false;
    QString lastError;
    for (int attempt = 0; attempt < 3 && !saved; ++attempt) {
        if (attempt > 0)
            QThread::msleep(attempt == 1 ? 50 : 150);
        saved = AppDatabase::instance()->saveInspectionResults(records);
        if (!saved)
            lastError = AppDatabase::instance()->lastDatabaseError();
    }
    if (!saved && error)
        *error = lastError;
    return saved;
}

bool defaultWriteAlarms(const QList<AlarmRecord> &alarms, QString *error)
{
    bool saved = false;
    QString lastError;
    for (int attempt = 0; attempt < 3 && !saved; ++attempt) {
        if (attempt > 0)
            QThread::msleep(attempt == 1 ? 50 : 150);
        saved = AppDatabase::instance()->addAlarms(alarms);
        if (!saved)
            lastError = AppDatabase::instance()->lastDatabaseError();
    }
    if (!saved && error)
        *error = lastError;
    return saved;
}

} // namespace

DbWriteQueue *DbWriteQueue::instance()
{
    // 进程级单例：故意不析构——后台线程随进程退出由系统回收，避免静态析构顺序与
    // 退出时卡在 SQLite 上；退出前由 MainWindow/main 显式 flush + spillRemaining。
    static DbWriteQueue *s_instance = new DbWriteQueue();
    return s_instance;
}

DbWriteQueue::DbWriteQueue()
{
    m_thread = std::thread([this] { workerLoop(); });
}

bool DbWriteQueue::enqueueRecords(const QList<InspectionRecord> &records)
{
    if (records.isEmpty())
        return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pendingRecords + records.size() > m_maxRecords)
        return false;
    m_recordBatches.push_back(records);
    m_pendingRecords += records.size();
    m_wakeCv.notify_one();
    return true;
}

bool DbWriteQueue::enqueueAlarm(const QString &module, const QString &level, const QString &message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_alarms.size()) >= m_maxAlarms)
        return false;
    m_alarms.push_back(AlarmJob{module, level, message});
    m_wakeCv.notify_one();
    return true;
}

int DbWriteQueue::flush(int timeoutMs)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto idle = [this] {
        return !m_active && m_recordBatches.empty() && m_alarms.empty();
    };
    if (timeoutMs <= 0) {
        // 0 = 只检查不等待
    } else {
        m_doneCv.wait_for(lock, std::chrono::milliseconds(timeoutMs), idle);
    }
    return m_pendingRecords + static_cast<int>(m_alarms.size()) + m_activeRecords + m_activeAlarms;
}

int DbWriteQueue::pendingCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pendingRecords + static_cast<int>(m_alarms.size());
}

QString DbWriteQueue::lastError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastError;
}

int DbWriteQueue::spillRemaining()
{
    std::deque<QList<InspectionRecord>> batches;
    std::deque<AlarmJob> alarms;
    QList<InspectionRecord> activeRecords;
    QList<AlarmRecord> activeAlarms;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        batches.swap(m_recordBatches);
        alarms.swap(m_alarms);
        m_pendingRecords = 0;
        // 正在写的一批也一并兜底：退出时后台线程可能还在重试/写库，进程退出会中断它；
        // 若它恰好写成功，重放按 recordId 幂等，不会重复入库。
        if (m_active) {
            activeRecords = m_activeRecordBatch;
            activeAlarms = m_activeAlarmBatch;
        }
    }
    if (batches.empty() && alarms.empty() && activeRecords.isEmpty() && activeAlarms.isEmpty())
        return 0;
    const QString dbPath = AppDatabase::instance()->databasePath();
    if (dbPath.isEmpty()) {
        qWarning() << "DbWriteQueue: 退出时仍有待写数据但数据库路径为空，无法兜底："
                   << "batches=" << batches.size() << "alarms=" << alarms.size();
        return static_cast<int>(batches.size() + alarms.size());
    }
    int failed = 0;
    QList<InspectionRecord> allRecords = activeRecords;
    for (const auto &batch : batches)
        allRecords += batch;
    if (!allRecords.isEmpty()) {
        QString spilled, spillError;
        if (!InspectionSpill::writeBatch(dbPath, allRecords, &spilled, &spillError)) {
            ++failed;
            qWarning().noquote() << "DbWriteQueue: 退出兜底写检测记录失败：" << spillError;
        } else {
            qWarning().noquote() << "DbWriteQueue: 退出时仍有" << allRecords.size()
                                 << "条检测结果未写库，已落到" << spilled;
        }
    }
    if (!alarms.empty() || !activeAlarms.isEmpty()) {
        QList<AlarmRecord> alarmRecords = activeAlarms;
        for (const AlarmJob &job : alarms) {
            AlarmRecord rec;
            rec.module = job.module;
            rec.level = job.level;
            rec.message = job.message;
            rec.timestamp = QDateTime::currentDateTimeUtc();
            alarmRecords.append(rec);
        }
        QString spilled, spillError;
        if (!InspectionSpill::writeAlarms(dbPath, alarmRecords, &spilled, &spillError)) {
            ++failed;
            qWarning().noquote() << "DbWriteQueue: 退出兜底写报警失败：" << spillError;
        } else {
            qWarning().noquote() << "DbWriteQueue: 退出时仍有" << alarmRecords.size()
                                 << "条报警未写库，已落到" << spilled;
        }
    }
    return failed;
}

void DbWriteQueue::setWritersForTest(RecordWriter records, AlarmWriter alarms)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_recordWriter = std::move(records);
    m_alarmWriter = std::move(alarms);
}

void DbWriteQueue::setLimitsForTest(int maxRecords, int maxAlarms)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_maxRecords = maxRecords > 0 ? maxRecords : kDefaultMaxPendingRecords;
    m_maxAlarms = maxAlarms > 0 ? maxAlarms : kDefaultMaxPendingAlarms;
}

void DbWriteQueue::setPausedForTest(bool paused)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_paused = paused;
    }
    if (!paused)
        m_wakeCv.notify_all();
}

int DbWriteQueue::writeCallsForTest() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeCalls;
}

int DbWriteQueue::mergedBatchesForTest() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_mergedBatches;
}

void DbWriteQueue::resetStatsForTest()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_writeCalls = 0;
    m_mergedBatches = 0;
}

void DbWriteQueue::reportFailure(const QString &message)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_lastError = message;
    }
    qWarning().noquote() << "DbWriteQueue:" << message;
    emit writeFailed(message);
}

void DbWriteQueue::workerLoop()
{
    for (;;) {
        QList<InspectionRecord> records;
        QList<AlarmRecord> alarms;
        int mergedBatches = 0;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wakeCv.wait(lock, [this] {
                return !m_paused && (!m_recordBatches.empty() || !m_alarms.empty());
            });
            // 空闲时合并：把当前已入队的多轮批次并成一次事务写库，减少提交次数。
            while (!m_recordBatches.empty()) {
                const QList<InspectionRecord> &front = m_recordBatches.front();
                if (!records.isEmpty() && records.size() + front.size() > kMaxMergeRecords)
                    break;
                records += front;
                ++mergedBatches;
                m_pendingRecords -= front.size();
                m_recordBatches.pop_front();
            }
            while (!m_alarms.empty()) {
                const AlarmJob &job = m_alarms.front();
                AlarmRecord rec;
                rec.module = job.module;
                rec.level = job.level;
                rec.message = job.message;
                rec.timestamp = QDateTime::currentDateTimeUtc();
                alarms.append(rec);
                m_alarms.pop_front();
            }
            m_active = true;
            m_activeRecords = records.size();
            m_activeAlarms = alarms.size();
            m_activeRecordBatch = records;
            m_activeAlarmBatch = alarms;
        }

        if (!records.isEmpty()) {
            RecordWriter writer;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                writer = m_recordWriter;
            }
            QString err;
            bool ok = false;
            try {
                ok = writer ? writer(records, &err) : defaultWriteRecords(records, &err);
            } catch (const std::exception &e) {
                err = QStringLiteral("写库函数异常：%1").arg(QString::fromLocal8Bit(e.what()));
            } catch (...) {
                err = QStringLiteral("写库函数抛出未知异常");
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_writeCalls;
                m_mergedBatches += mergedBatches;
            }
            if (!ok) {
                const QString dbPath = AppDatabase::instance()->databasePath();
                QString spilled;
                QString spillError;
                bool spilledOk = false;
                if (dbPath.isEmpty())
                    spillError = InspectionSpill::missingDbPathReason();
                else
                    spilledOk = InspectionSpill::writeBatch(dbPath, records, &spilled, &spillError);
                reportFailure(spilledOk
                    ? InspectionSpill::recordFailureMessage(static_cast<int>(records.size()), err, spilled)
                    : InspectionSpill::recordFailureSpillFailedMessage(
                          static_cast<int>(records.size()), err, spillError));
            }
        }

        if (!alarms.isEmpty()) {
            AlarmWriter writer;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                writer = m_alarmWriter;
            }
            QString err;
            bool ok = false;
            try {
                ok = writer ? writer(alarms, &err) : defaultWriteAlarms(alarms, &err);
            } catch (const std::exception &e) {
                err = QStringLiteral("写库函数异常：%1").arg(QString::fromLocal8Bit(e.what()));
            } catch (...) {
                err = QStringLiteral("写库函数抛出未知异常");
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_writeCalls;
            }
            if (!ok) {
                const QString dbPath = AppDatabase::instance()->databasePath();
                QString spilled;
                QString spillError;
                bool spilledOk = false;
                if (dbPath.isEmpty())
                    spillError = InspectionSpill::missingDbPathReason();
                else
                    spilledOk = InspectionSpill::writeAlarms(dbPath, alarms, &spilled, &spillError);
                reportFailure(spilledOk
                    ? QStringLiteral("有 %1 条报警未能写入数据库：%2。已落到 %3（JSONL）")
                          .arg(alarms.size()).arg(err).arg(spilled)
                    : QStringLiteral("有 %1 条报警未能写入数据库，且落盘兜底也失败：%2。兜底原因：%3")
                          .arg(alarms.size()).arg(err).arg(spillError));
            }
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_active = false;
            m_activeRecords = 0;
            m_activeAlarms = 0;
            m_activeRecordBatch.clear();
            m_activeAlarmBatch.clear();
        }
        m_doneCv.notify_all();
    }
}
