#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include <opencv2/core.hpp>
#include "ImageFrame.h"

/// 存图后台队列（WS-19）：把图像编码与写盘从检测线程移到后台线程。
///
/// 口径（计划第 6 节原则 2/3）：
///  · 队列有上限（张数 + 字节预算）：满了先等 enqueueWaitMs，仍满则拒绝入队，
///    由「输出图像」节点判红并写原因（本轮不存图，不静默丢）。
///  · 后台线程串行写盘：ImageFileIO::write → SavedImageLedger::record → schedulePurge。
///  · 写失败：报警 + 记到对应轮次（runId/roundId 有效时补一条 NG 记录）+ saveFailed 信号，
///    不静默丢。
///  · flush(timeoutMs)：停止/退出时先写完队列；超时返回剩余张数与路径，由调用方记录/报警。
class ImageSaveQueue : public QObject
{
    Q_OBJECT
public:
    struct Job {
        QString path;
        QString root;          ///< 存图根目录（登记与过期清理用）
        QString nodeName;      ///< 节点全名（失败报警/记录用）
        QString flowName;
        QString runId;
        quint64 roundId = 0;
        int maxSaveDays = 0;
        std::vector<int> encodeParams;
        ImageFrame image;
    };
    using Writer = std::function<bool(const QString &path, const cv::Mat &image,
                                      const std::vector<int> &encodeParams, QString *error)>;

    static ImageSaveQueue *instance();

    /// 入队一张待存图；队列满时最多等待 waitMs 毫秒。返回 false 时 error 写原因。
    bool enqueue(Job job, int waitMs, QString *error);
    /// 等待队列清空（含正在写的一张）；返回超时后仍未完成的张数，remainingPaths 写这些路径。
    int flush(int timeoutMs, QStringList *remainingPaths = nullptr);
    /// 进程退出专用：先 flush(timeoutMs)；仍排队的图在本线程同步写完（写失败照常报警/记轮次），
    /// 再等正在写的一张一小会儿；返回最终仍未写完的张数，remainingPaths 写这些路径。
    int drainForExit(int timeoutMs, QStringList *remainingPaths = nullptr);
    /// 当前排队 + 在写张数
    int pendingCount() const;
    qint64 pendingBytes() const;
    QString lastError() const;
    /// 该路径是否已在队列中或正在写（序号分配据此避开尚未落盘的文件名）。
    bool isPending(const QString &path) const;

    /// 测试注入：替换写盘函数（默认 ImageFileIO::write）；传空恢复默认。
    void setWriterForTest(Writer writer);
    /// 测试注入：调整上限（默认 kDefaultMaxImages / kDefaultMaxBytes）。
    void setLimitsForTest(int maxImages, qint64 maxBytes);
    /// 测试注入：暂停/恢复后台线程取任务（构造队列满与 flush 超时场景）。
    void setPausedForTest(bool paused);

    static constexpr int kDefaultMaxImages = 64;
    static constexpr qint64 kDefaultMaxBytes = qint64(1024) * 1024 * 1024;

signals:
    /// 后台存图失败（在后台线程发出；接收方按队列连接处理）。
    void saveFailed(const QString &nodeName, const QString &path, const QString &reason);

private:
    ImageSaveQueue();
    void workerLoop();
    bool writeJob(const Job &job, QString *error);
    void reportFailure(const Job &job, const QString &reason);
    static qint64 jobBytes(const Job &job);

    mutable std::mutex m_mutex;
    std::condition_variable m_wakeCv;
    std::condition_variable m_doneCv;
    std::deque<Job> m_queue;
    qint64 m_queuedBytes = 0;
    bool m_busy = false;
    bool m_paused = false;
    QString m_activePath;
    int m_maxImages = kDefaultMaxImages;
    qint64 m_maxBytes = kDefaultMaxBytes;
    QString m_lastError;
    Writer m_writer;
    std::thread m_thread;
};
