#pragma once

#include <QByteArray>
#include <QStringList>
#include <QVector>
#include <QString>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <opencv2/core.hpp>

/// 一个批次条目（名称 + 原始 8 位图像；解包时再编码 PNG）
struct LargeImageEntry {
    QString name;
    cv::Mat image;
};

/// 采集策略·大文件存图（对标 VisionMaster 4.4 手册 11.5）：
/// 多个输出图像模块的存图请求先攒在内存，达到批量张数/内存预算后交给后台写盘线程
/// 统一写成一个 .dat，降低高频小文件写入对磁盘的压力；.dat 由本类的 readBatch/extractBatch 解包。
///
/// 线程安全：append/flush/setSettings 可在执行线程与 UI 线程并发调用（内部互斥锁）。
/// 落盘由专用后台线程执行，append 只做内存入批/排队，不等待磁盘 I/O；
/// flush 与设置切换是显式同步屏障，会等待后台队列完成并返回成败。
class LargeFileImageStore
{
public:
    struct Settings {
        bool enabled = false;
        QString directory;      ///< .dat 保存目录（启用时必须非空）
        int batchSize = 100;    ///< 每批张数（达到即交给后台落盘）
    };

    static LargeFileImageStore *instance();

    Settings settings() const;
    /// OP-083：写闸优先、已登录非 Engineer 拒绝；空串放行。界面与写入口共用同一判据。
    static QString settingsWriteRefusalReason();
    /// 写设置；路径/批量/开关变化前先把未满批次及后台队列同步落盘（避免旧目录数据写进新目录）。
    /// 返回 false 时设置未生效，原因写入 error。
    bool setSettings(const Settings &settings, QString *error = nullptr);
    bool enabled() const;
    /// 内存中尚未确认落盘的张数（当前累积批次 + 后台排队/写入中）
    int pendingCount() const;
    /// 最近一次后台落盘失败原因；成功后清空
    QString lastWriteError() const;
    /// 测试用（OP-072）：设置下一次落盘起始批次序号，用于验证同秒同名冲突时跳过已占用序号。
    void setBatchSeqForTest(int seq);
    /// 测试用（OP-072）：临时文件写完、改名落最终批次前回调当前目标路径，用于注入并发占名竞争。
    /// 回调在后台写盘线程执行，测试应以 flush() 作为完成屏障后再读取其副作用。
    void setPreRenameHookForTest(std::function<void(const QString &finalPath)> hook);

    /// 追加一张 8 位图像（1/3/4 通道）。采集侧只克隆原始像素入批、不做 PNG 压缩/磁盘写，
    /// 达到批量张数或内存预算后交给后台线程落盘。成功仅表示图像已被接收；
    /// 后台写失败时旧批次保留待重试，并由 lastWriteError()/flush()/后续 append 暴露。
    /// batchFile 保留接口兼容但恒为空（后台写入完成前无法同步返回实际路径）。
    /// 后台失败、配置切换或积压达到内存/队列上限时拒绝接收新图，保证待写内存有界。
    bool append(const cv::Mat &image, const QString &sourceName,
                QString *batchFile, QString *error);
    /// 同步屏障：把未满一批交给后台并等待其与已排队批次全部落盘完成。
    /// P10：区分"无数据"与"写失败"，不能都返回 0；失败时未落盘批次仍保留待重试。
    enum class FlushResult { NothingToFlush, Written, Failed };
    FlushResult flush(QString *error = nullptr);

    /// 大文件存图失败的统一原因文案（存图节点共用，避免跨文件重复字面量）
    static QString failureMessage(const QString &why);

    /// 读取 .dat（解包工具与测试共用）：兼容 VFPIMG01（PNG 条目）与 VFPIMG02/VFPIMG03（原始像素）。
    /// VFPIMG03 会校验整批 CRC32；VFPIMG01 条目在此解码为 cv::Mat。返回全部原始图像
    static bool readBatch(const QString &path, QVector<LargeImageEntry> *entries,
                          QString *error);
    /// 只读取批次内条目名称（不解码像素/不做整批 CRC），供解包覆盖确认等预检使用
    static bool readBatchNames(const QString &path, QStringList *names, QString *error);
    /// 流式解包到目录：每个条目编码 PNG 写成 <序号>_<名称>.png；逐条读取控制内存。
    /// 先校验批次结构/CRC 再写出，避免损坏批次写出半套 PNG；返回写出的文件数。
    /// progress：可选回调（已完成条数, 总条数），返回 false 请求取消。
    static int extractBatch(const QString &path, const QString &outDir, QString *error,
                            const std::function<bool(int done, int total)> &progress = {});

private:
    struct WriteJob {
        QVector<LargeImageEntry> entries;
        qint64 bytes = 0;
        QString directory;   ///< 入队时快照的保存目录，后台写盘不再读 UI 可变设置
    };
    enum class WorkerState { Idle, Writing, Failed };

    LargeFileImageStore();
    ~LargeFileImageStore();
    /// 后台写盘线程主循环：串行 FIFO 写盘，失败保留队首批次并等待重试触发
    void writerLoop();
    /// 持锁调用：当前待写总张数（累积 + 排队/在写）
    int pendingCountLocked() const { return m_pending.size() + m_queuedEntries; }
    /// 持锁调用：把当前累积批次移入后台队列（并唤醒写盘线程）
    void enqueuePendingLocked();
    /// 持锁调用：后台失败态下请求一次重试
    void requestRetryLocked();
    /// 后台线程调用（不持 m_mutex）：把单个批次写成 .dat（临时文件 + 原子改名）
    bool writeJob(const WriteJob &job, int startSeq, const std::function<void(const QString &)> &hook,
                  QString *outPath, QString *error, int *nextSeq);
    /// 持锁调用：等待队列清空（成功）或后台失败（返回 false）；等待时释放锁
    bool waitForWritesLocked(std::unique_lock<std::mutex> &lock, QString *error);
    void persistSettings() const;
    void persistBatchSeq(int seq) const;

    mutable std::mutex m_mutex;
    mutable std::mutex m_persistMutex;   ///< 串行 UI 配置持久化与后台批次序号持久化
    std::condition_variable m_wakeCv;    ///< 唤醒后台线程（新批次/重试/停止）
    std::condition_variable m_doneCv;    ///< 唤醒 flush/setSettings 等待者（完成/失败）
    Settings m_settings;
    QVector<LargeImageEntry> m_pending;
    qint64 m_pendingBytes = 0;   ///< 当前累积批次的内存占用（防止“每批张数”设太大导致 OOM）
    std::deque<WriteJob> m_queue;   ///< 后台待写队列（FIFO）；失败时队首保留原批次
    qint64 m_queuedBytes = 0;       ///< 排队 + 在写批次的字节数（失败保留时不清零）
    int m_queuedEntries = 0;        ///< 排队 + 在写批次的张数
    WorkerState m_workerState = WorkerState::Idle;
    bool m_retryRequested = false;  ///< 失败态下的一次重试令牌
    bool m_stop = false;            ///< 析构停止后台线程
    bool m_settingsChanging = false;   ///< 设置切换等待落盘期间拒绝新图
    QString m_lastWriteError;
    int m_batchSeq = 0;   ///< 同秒内多次落盘时的序号，避免文件名冲突
    std::function<void(const QString &)> m_preRenameHookForTest;   ///< 仅测试注入
    std::thread m_writerThread;
};
