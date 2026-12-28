#include "ImageSaveQueue.h"
#include "AppDatabase.h"
#include "DbWriteQueue.h"
#include "ImageFileIO.h"
#include "InspectionSpill.h"
#include "OpencvUtil.h"
#include "SavedImageLedger.h"

#include <QDateTime>
#include <QDebug>
#include <QUuid>

ImageSaveQueue *ImageSaveQueue::instance()
{
    // 进程级单例：故意不析构——后台线程随进程退出由系统回收，避免静态析构顺序问题；
    // 退出前由 MainWindow/main 显式 flush，超时剩余由调用方记录/报警。
    static ImageSaveQueue *s_instance = new ImageSaveQueue();
    return s_instance;
}

ImageSaveQueue::ImageSaveQueue()
{
    m_thread = std::thread([this] { workerLoop(); });
}

qint64 ImageSaveQueue::jobBytes(const Job &job)
{
    const cv::Mat &mat = job.image.mat();
    if (mat.empty())
        return 0;
    return static_cast<qint64>(mat.total()) * static_cast<qint64>(mat.elemSize());
}

bool ImageSaveQueue::enqueue(Job job, int waitMs, QString *error)
{
    if (error)
        error->clear();
    const qint64 bytes = jobBytes(job);
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto hasSpace = [this, bytes] {
        if (static_cast<int>(m_queue.size()) >= m_maxImages)
            return false;
        // 队列为空时允许单张超预算的大图入队，避免永远存不出去。
        return m_queue.empty() || m_queuedBytes + bytes <= m_maxBytes;
    };
    if (!hasSpace()) {
        if (waitMs > 0)
            m_doneCv.wait_for(lock, std::chrono::milliseconds(waitMs), hasSpace);
        if (!hasSpace()) {
            if (error)
                *error = QStringLiteral("存图队列已满（上限 %1 张 / %2 MB，当前排队 %3 张）：本轮未存图")
                             .arg(m_maxImages)
                             .arg(m_maxBytes / (1024 * 1024))
                             .arg(m_queue.size());
            return false;
        }
    }
    m_queue.push_back(std::move(job));
    m_queuedBytes += bytes;
    m_wakeCv.notify_one();
    return true;
}

int ImageSaveQueue::flush(int timeoutMs, QStringList *remainingPaths)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto idle = [this] { return m_queue.empty() && !m_busy; };
    if (timeoutMs > 0)
        m_doneCv.wait_for(lock, std::chrono::milliseconds(timeoutMs), idle);
    const int remaining = static_cast<int>(m_queue.size()) + (m_busy ? 1 : 0);
    if (remainingPaths) {
        remainingPaths->clear();
        if (m_busy && !m_activePath.isEmpty())
            remainingPaths->append(m_activePath);
        for (const Job &job : m_queue)
            remainingPaths->append(job.path);
    }
    return remaining;
}

int ImageSaveQueue::drainForExit(int timeoutMs, QStringList *remainingPaths)
{
    // WS-19：退出前先等后台线程写完（有界）；仍排队的图在本线程同步写完，避免退出丢图。
    const int remaining = flush(timeoutMs, remainingPaths);
    if (remaining == 0)
        return 0;
    std::deque<Job> jobs;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        jobs.swap(m_queue);
        m_queuedBytes = 0;
    }
    QStringList failed;
    for (Job &job : jobs) {
        QString why;
        bool ok = false;
        try {
            ok = writeJob(job, &why);
        } catch (const std::exception &e) {
            why = QStringLiteral("存图线程异常：%1").arg(QString::fromLocal8Bit(e.what()));
        } catch (...) {
            why = QStringLiteral("存图线程抛出未知异常");
        }
        if (!ok) {
            reportFailure(job, why);
            failed.append(job.path);
        }
    }
    // 正在写的一张：再等一小会儿；仍未完成则把路径一并报出。
    QStringList activePaths;
    const int stillActive = flush(2000, &activePaths);
    if (remainingPaths) {
        remainingPaths->clear();
        remainingPaths->append(activePaths);
        remainingPaths->append(failed);
    }
    return stillActive + failed.size();
}

int ImageSaveQueue::pendingCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_queue.size()) + (m_busy ? 1 : 0);
}

qint64 ImageSaveQueue::pendingBytes() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_queuedBytes;
}

QString ImageSaveQueue::lastError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastError;
}

bool ImageSaveQueue::isPending(const QString &path) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_busy && m_activePath == path)
        return true;
    for (const Job &job : m_queue) {
        if (job.path == path)
            return true;
    }
    return false;
}

void ImageSaveQueue::setWriterForTest(Writer writer)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_writer = std::move(writer);
}

void ImageSaveQueue::setLimitsForTest(int maxImages, qint64 maxBytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_maxImages = maxImages > 0 ? maxImages : kDefaultMaxImages;
    m_maxBytes = maxBytes > 0 ? maxBytes : kDefaultMaxBytes;
}

void ImageSaveQueue::setPausedForTest(bool paused)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_paused = paused;
    }
    if (!paused)
        m_wakeCv.notify_all();
}

bool ImageSaveQueue::writeJob(const Job &job, QString *error)
{
    Writer writer;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        writer = m_writer;
    }
    cv::Mat mat = OpencvUtil::imageToMatView(job.image);
    if (mat.empty()) {
        if (error)
            *error = QStringLiteral("输入图像为空或通道数不支持");
        return false;
    }
    if (writer) {
        if (!writer(job.path, mat, job.encodeParams, error))
            return false;
    } else {
        if (!ImageFileIO::write(job.path, mat, error, job.encodeParams))
            return false;
    }
    if (!SavedImageLedger::record(job.root, job.path))
        qWarning().noquote() << "ImageSaveQueue: 图片已保存但登记失败，不会被自动清理：" << job.path;
    SavedImageLedger::schedulePurge(job.root, job.maxSaveDays);
    return true;
}

void ImageSaveQueue::reportFailure(const Job &job, const QString &reason)
{
    const QString message = QStringLiteral("存图失败：%1（%2）").arg(job.path, reason);
    qWarning().noquote() << "ImageSaveQueue:" << message;
    const QString dbPath = AppDatabase::instance()->databasePath();
    if (!dbPath.isEmpty()) {
        DbWriteQueue *dbQueue = DbWriteQueue::instance();
        const QString module = job.nodeName.isEmpty() ? QStringLiteral("输出图像") : job.nodeName;
        if (!dbQueue->enqueueAlarm(module, QStringLiteral("Error"), message)) {
            // 报警队列满：退回同步写（不静默丢）；写失败再报错。
            if (AppDatabase::instance()->addAlarm(module, QStringLiteral("Error"), message) < 0)
                qWarning().noquote() << "ImageSaveQueue: 报警写库失败：" << message;
        }
        if (!job.runId.isEmpty() && job.roundId > 0) {
            InspectionRecord record;
            record.runId = job.runId;
            record.roundId = job.roundId;
            record.flowName = job.flowName;
            record.nodeName = job.nodeName;
            record.passed = false;
            record.value = QStringLiteral("存图失败：%1").arg(reason);
            record.timestamp = QDateTime::currentDateTimeUtc();
            record.recordId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            if (!dbQueue->enqueueRecords({record})) {
                QString spilled;
                QString spillError;
                if (!InspectionSpill::writeBatch(dbPath, {record}, &spilled, &spillError))
                    qWarning().noquote() << "ImageSaveQueue: 失败记录兜底写盘失败：" << spillError;
            }
        }
    }
    emit saveFailed(job.nodeName, job.path, reason);
}

void ImageSaveQueue::workerLoop()
{
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wakeCv.wait(lock, [this] { return !m_paused && !m_queue.empty(); });
            job = std::move(m_queue.front());
            m_queue.pop_front();
            m_queuedBytes -= jobBytes(job);
            m_busy = true;
            m_activePath = job.path;
        }
        QString why;
        bool ok = false;
        try {
            ok = writeJob(job, &why);
        } catch (const std::exception &e) {
            why = QStringLiteral("存图线程异常：%1").arg(QString::fromLocal8Bit(e.what()));
        } catch (...) {
            why = QStringLiteral("存图线程抛出未知异常");
        }
        // 先补报警/失败记录再置空闲：flush 返回时失败已入队，调用方不会读到半截状态。
        if (!ok)
            reportFailure(job, why);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_busy = false;
            m_activePath.clear();
            if (!ok)
                m_lastError = why;
        }
        m_doneCv.notify_all();
    }
}
