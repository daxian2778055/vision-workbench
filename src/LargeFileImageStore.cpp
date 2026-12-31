#include "LargeFileImageStore.h"
#include "VmSharedText.h"
#include "SessionManager.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <vector>
#include <opencv2/imgcodecs.hpp>

namespace {
constexpr char kMagicV1[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '1'};   // v1：条目为 PNG
constexpr char kMagicV2[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '2'};   // v2：原始像素，无校验
constexpr char kMagicV3[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '3'};   // v3：原始像素 + 整批 CRC32
constexpr char kMagic[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '3'};
constexpr int kMaxEntries = 100000;   ///< 防坏文件：条目数上界
constexpr int kMaxEntryBytes = 64 * 1024 * 1024;  ///< 单张原始像素/PNG 上界，防坏文件声明超大长度触发巨量分配
constexpr int kMaxNameBytes = 4096;   ///< 条目名称 UTF-8 字节上界（读写侧同限）
/// 单批内存预算：batchSize 可能被设成很大（现场常见 1000+），5MP 彩色原始图单张 15MB，
/// 只按张数攒批会把内存吃光。超过预算就提前交给后台（批次文件略小，但不会 OOM）。
constexpr qint64 kMaxPendingBytes = 256LL * 1024 * 1024;
/// 后台落盘期间的总内存上限（当前累积批次 + 排队 + 在写）：允许一批在写、一批在攒，
/// 防止磁盘慢/卡死时待写队列无限增长；达到上限时 append 拒绝新图并报因。
constexpr qint64 kMaxBufferedBytes = 2 * kMaxPendingBytes;
/// 后台排队批次数上限（含在写批次）：防止小图批（如 batchSize=1）在慢盘上无限积压。
constexpr int kMaxOutstandingBatches = 8;
/// 临时文件序号：进程内唯一，配合 PID 避免多进程共享目录时互写同一个 .tmp。
std::atomic<quint64> s_tmpCounter{0};

quint32 crc32Update(quint32 crc, const void *data, qint64 len)
{
    static const std::array<quint32, 256> table = []() {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int bit = 0; bit < 8; ++bit)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    const auto *p = static_cast<const uchar *>(data);
    for (qint64 i = 0; i < len; ++i)
        crc = table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    return crc;
}

void encodeU32(quint32 value, uchar out[4])
{
    out[0] = static_cast<uchar>(value & 0xFFu);
    out[1] = static_cast<uchar>((value >> 8) & 0xFFu);
    out[2] = static_cast<uchar>((value >> 16) & 0xFFu);
    out[3] = static_cast<uchar>((value >> 24) & 0xFFu);
}

quint32 decodeU32(const uchar in[4])
{
    return quint32(in[0]) | (quint32(in[1]) << 8) | (quint32(in[2]) << 16)
           | (quint32(in[3]) << 24);
}

/// 批次文件顺序读取器：
///  - VFPIMG01：兼容旧版 PNG 条目（读出时解码为 cv::Mat），无整批校验；
///  - VFPIMG02：兼容原始像素 v2（严格校验类型/尺寸），无整批校验；
///  - VFPIMG03：当前写出版本，原始像素 + 文件尾 CRC32（覆盖 magic/count/全部条目）。
/// nextEntry 逐条读取以控制解包内存峰值；scan 仅校验结构/CRC 不解码像素。
class BatchReader
{
public:
    enum class Format { V1Png, V2Raw, V3RawCrc };

    bool open(const QString &path, QString *error)
    {
        m_file.setFileName(path);
        if (!m_file.open(QIODevice::ReadOnly)) {
            setError(error, QStringLiteral("无法打开文件：%1").arg(path));
            return false;
        }
        m_format = Format::V2Raw;
        m_count = 0;
        m_index = 0;
        m_crc = 0xFFFFFFFFu;
        char magic[8] = {0};
        if (!readRawNoHash(magic, 8, error)) {
            setError(error, QStringLiteral("文件过短或读取失败"));
            return false;
        }
        if (std::memcmp(magic, kMagicV1, 8) == 0) {
            m_format = Format::V1Png;
        } else if (std::memcmp(magic, kMagicV2, 8) == 0) {
            m_format = Format::V2Raw;
        } else if (std::memcmp(magic, kMagicV3, 8) == 0) {
            m_format = Format::V3RawCrc;
            m_crc = crc32Update(m_crc, magic, 8);
        } else {
            setError(error, QStringLiteral("不是有效的大文件存图数据（文件头不匹配）"));
            return false;
        }
        quint32 count = 0;
        if (!readU32(&count, error)) {
            setError(error, QStringLiteral("文件头损坏"));
            return false;
        }
        if (count > static_cast<quint32>(kMaxEntries)) {
            setError(error, QStringLiteral("条目数异常（%1）").arg(count));
            return false;
        }
        m_count = count;
        return true;
    }

    int count() const { return static_cast<int>(m_count); }

    bool nextEntry(LargeImageEntry *entry, QString *error)
    {
        if (m_index >= m_count) {
            setError(error, QStringLiteral("条目序号越界"));
            return false;
        }
        EntryHeader header;
        if (!readHeader(&header, error))
            return false;
        LargeImageEntry result;
        result.name = header.name;
        if (m_format == Format::V1Png) {
            QByteArray png;
            png.resize(static_cast<int>(header.payloadBytes));
            if (!readPayload(png.data(), header.payloadBytes, error)) {
                setError(error, QStringLiteral("第 %1 条数据损坏或超出大小上限").arg(m_index + 1));
                return false;
            }
            try {
                const cv::Mat encoded(1, png.size(), CV_8UC1,
                                      const_cast<char *>(png.constData()));
                result.image = cv::imdecode(encoded, cv::IMREAD_UNCHANGED);
            } catch (const cv::Exception &) {
                result.image.release();
            }
            if (result.image.empty()) {
                setError(error, QStringLiteral("第 %1 条 PNG 解码失败").arg(m_index + 1));
                return false;
            }
        } else {
            try {
                result.image.create(header.rows, header.cols, header.type);
            } catch (const cv::Exception &) {
                setError(error, QStringLiteral("第 %1 条图像分配失败").arg(m_index + 1));
                return false;
            }
            if (!readPayload(result.image.data, header.payloadBytes, error)) {
                setError(error, QStringLiteral("第 %1 条像素数据不完整").arg(m_index + 1));
                return false;
            }
        }
        ++m_index;
        if (entry) *entry = std::move(result);
        return true;
    }

    /// 顺序校验全文件结构与尺寸；verifyCrc=true 时同时验证 V3 整批 CRC32。
    /// names 非空时收集条目名（不解码像素、不因校验 CRC 而读像素）。
    bool scan(bool verifyCrc, QStringList *names, QString *error)
    {
        while (m_index < m_count) {
            EntryHeader header;
            if (!readHeader(&header, error))
                return false;
            if (names) names->append(header.name);
            const bool hashPayload = verifyCrc && m_format == Format::V3RawCrc;
            if (!skipPayload(header.payloadBytes, hashPayload, error))
                return false;
            ++m_index;
        }
        return finish(verifyCrc, error);
    }

    bool finish(bool verifyCrc, QString *error)
    {
        if (m_index != m_count) {
            setError(error, QStringLiteral("批次条目未读完"));
            return false;
        }
        if (m_format == Format::V3RawCrc) {
            if (!verifyCrc) {
                // 元数据预检：只确认尾部校验字段存在，不读取/比对像素 CRC
                if (m_file.size() - m_file.pos() != 4) {
                    setError(error, QStringLiteral("批次文件尾不完整"));
                    return false;
                }
                m_file.seek(m_file.size());
                return true;
            }
            if (payloadRemaining() != 0) {
                setError(error, QStringLiteral("批次条目长度与文件大小不一致"));
                return false;
            }
            uchar tail[4] = {0};
            if (!readRawNoHash(reinterpret_cast<char *>(tail), 4, error)) {
                setError(error, QStringLiteral("批次校验字段缺失"));
                return false;
            }
            const quint32 stored = decodeU32(tail);
            const quint32 actual = m_crc ^ 0xFFFFFFFFu;
            if (stored != actual) {
                setError(error, QStringLiteral("批次校验失败（数据损坏）"));
                return false;
            }
            if (!m_file.atEnd()) {
                setError(error, QStringLiteral("批次尾部存在多余数据"));
                return false;
            }
            return true;
        }
        // V1/V2 无整批校验；仍要求条目恰好消费完文件，防止截断/拼接文件被当成功
        if (m_file.size() - m_file.pos() != 0) {
            setError(error, QStringLiteral("批次尾部存在多余数据"));
            return false;
        }
        return true;
    }

private:
    struct EntryHeader {
        QString name;
        int rows = 0;
        int cols = 0;
        int type = 0;
        bool png = false;
        qint64 payloadBytes = 0;
    };

    static void setError(QString *error, const QString &why)
    {
        if (error) *error = why;
    }

    qint64 trailerBytes() const { return m_format == Format::V3RawCrc ? 4 : 0; }
    qint64 payloadRemaining() const
    {
        const qint64 left = m_file.size() - m_file.pos() - trailerBytes();
        return left < 0 ? -1 : left;
    }

    bool readRawNoHash(char *dst, qint64 bytes, QString *error)
    {
        qint64 got = 0;
        while (got < bytes) {
            const qint64 n = m_file.read(dst + got, bytes - got);
            if (n <= 0) {
                setError(error, QStringLiteral("读取批次文件失败或数据不完整"));
                return false;
            }
            got += n;
        }
        return true;
    }

    bool readPayload(void *dst, qint64 bytes, QString *error)
    {
        if (bytes < 0 || bytes > payloadRemaining()) {
            setError(error, QStringLiteral("批次数据不完整或超出文件范围"));
            return false;
        }
        if (bytes == 0)
            return true;
        if (!readRawNoHash(static_cast<char *>(dst), bytes, error))
            return false;
        if (m_format == Format::V3RawCrc)
            m_crc = crc32Update(m_crc, dst, bytes);
        return true;
    }

    bool skipPayload(qint64 bytes, bool hashPayload, QString *error)
    {
        if (bytes < 0 || bytes > payloadRemaining()) {
            setError(error, QStringLiteral("批次条目长度超出文件范围"));
            return false;
        }
        if (bytes == 0)
            return true;
        if (hashPayload && m_format == Format::V3RawCrc) {
            std::vector<uchar> buffer(1024 * 1024);
            qint64 left = bytes;
            while (left > 0) {
                const qint64 chunk = std::min<qint64>(left, static_cast<qint64>(buffer.size()));
                if (!readPayload(buffer.data(), chunk, error))
                    return false;
                left -= chunk;
            }
            return true;
        }
        if (!m_file.seek(m_file.pos() + bytes)) {
            setError(error, QStringLiteral("批次文件跳转失败"));
            return false;
        }
        return true;
    }

    bool readU32(quint32 *value, QString *error)
    {
        uchar bytes[4] = {0};
        if (!readPayload(bytes, 4, error))
            return false;
        *value = decodeU32(bytes);
        return true;
    }

    bool readHeader(EntryHeader *header, QString *error)
    {
        quint32 nameLen = 0;
        if (!readU32(&nameLen, error)) {
            setError(error, QStringLiteral("第 %1 条名称损坏").arg(m_index + 1));
            return false;
        }
        if (nameLen > static_cast<quint32>(kMaxNameBytes)) {
            setError(error, QStringLiteral("第 %1 条名称过长（超过 4096 字节）").arg(m_index + 1));
            return false;
        }
        QByteArray nameBytes;
        nameBytes.resize(static_cast<int>(nameLen));
        if (nameLen > 0 && !readPayload(nameBytes.data(), nameLen, error)) {
            setError(error, QStringLiteral("第 %1 条名称损坏").arg(m_index + 1));
            return false;
        }
        header->name = QString::fromUtf8(nameBytes);
        if (m_format == Format::V1Png) {
            quint32 pngLen = 0;
            if (!readU32(&pngLen, error)) {
                setError(error, QStringLiteral("第 %1 条数据头损坏").arg(m_index + 1));
                return false;
            }
            if (pngLen == 0 || pngLen > static_cast<quint32>(kMaxEntryBytes)) {
                setError(error, QStringLiteral("第 %1 条数据损坏或超出大小上限").arg(m_index + 1));
                return false;
            }
            header->png = true;
            header->payloadBytes = pngLen;
            return true;
        }
        quint32 rowsBits = 0, colsBits = 0, typeBits = 0;
        if (!readU32(&rowsBits, error) || !readU32(&colsBits, error)
            || !readU32(&typeBits, error)) {
            setError(error, QStringLiteral("第 %1 条图像头损坏").arg(m_index + 1));
            return false;
        }
        const qint32 rows = static_cast<qint32>(rowsBits);
        const qint32 cols = static_cast<qint32>(colsBits);
        const qint32 type = static_cast<qint32>(typeBits);
        if (rows <= 0 || cols <= 0) {
            setError(error, QStringLiteral("第 %1 条图像头损坏").arg(m_index + 1));
            return false;
        }
        const int depth = CV_MAT_DEPTH(type);
        const int channels = CV_MAT_CN(type);
        // 写侧只产出 1/3/4 通道 8U；读侧允许 2 通道或带高位标志的 type 会把坏文件拖到
        // 解包阶段才失败，这里要求精确等于标准 type。
        if (depth != CV_8U || (channels != 1 && channels != 3 && channels != 4)
            || type != CV_MAKETYPE(CV_8U, channels)) {
            setError(error, QStringLiteral("第 %1 条图像类型不支持").arg(m_index + 1));
            return false;
        }
        const qint64 rowStride = qint64(cols) * qint64(CV_ELEM_SIZE(type));
        if (rowStride <= 0 || qint64(rows) > kMaxEntryBytes / rowStride) {
            setError(error, QStringLiteral("第 %1 条超出大小上限").arg(m_index + 1));
            return false;
        }
        header->rows = rows;
        header->cols = cols;
        header->type = type;
        header->png = false;
        header->payloadBytes = qint64(rows) * rowStride;
        return true;
    }

    QFile m_file;
    Format m_format = Format::V2Raw;
    quint32 m_count = 0;
    quint32 m_index = 0;
    quint32 m_crc = 0xFFFFFFFFu;
};
}   // namespace

LargeFileImageStore::LargeFileImageStore()
{
    QSettings s;
    m_settings.enabled = s.value(QStringLiteral("acq/largeFileEnabled"), false).toBool();
    m_settings.directory = s.value(QStringLiteral("acq/largeFileDirectory"), QString()).toString();
    m_settings.batchSize =
        qBound(1, s.value(QStringLiteral("acq/largeFileBatchSize"), 100).toInt(), 10000);
    // P10：批次序号持久化——重启同秒落盘不撞名（此前 m_batchSeq 恒从 0 起）
    m_batchSeq = qBound(0, s.value(QStringLiteral("acq/largeFileBatchSeq"), 0).toInt(), 9999);
    m_writerThread = std::thread(&LargeFileImageStore::writerLoop, this);
}

LargeFileImageStore::~LargeFileImageStore()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    m_wakeCv.notify_all();
    if (m_writerThread.joinable())
        m_writerThread.join();
}

LargeFileImageStore *LargeFileImageStore::instance()
{
    static LargeFileImageStore s_store;
    return &s_store;
}

LargeFileImageStore::Settings LargeFileImageStore::settings() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_settings;
}

QString LargeFileImageStore::settingsWriteRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    if (!session->writeGateRefusal().isEmpty())
        return session->writeGateRefusal();
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改大文件存图设置（需要工程师或以上角色）");
    return QString();
}

bool LargeFileImageStore::setSettings(const Settings &settings, QString *error)
{
    // OP-083：采集落盘配置属于工程配置，写操作闸/只读角色下拒绝（启动时读配置不走本入口）。
    // VM 4.4 对标：运行开关归操作员，采集/存图配置归工程配置。
    const QString refusal = settingsWriteRefusalReason();
    if (!refusal.isEmpty()) {
        if (error)
            *error = refusal;
        return false;
    }
    std::unique_lock<std::mutex> lock(m_mutex);
    Settings next = settings;
    next.batchSize = qBound(1, next.batchSize, 10000);
    next.directory = next.directory.trimmed();
    if (next.enabled && next.directory.isEmpty()) {
        if (error) *error = QStringLiteral("启用大文件存图前需设置保存路径");
        return false;
    }
    if (m_settingsChanging) {
        if (error) *error = QStringLiteral("大文件存图设置正在切换，请稍后重试");
        return false;
    }

    // 目录/批量/开关变化前先把未满批次及已排队批次同步落盘：否则旧目录的图会被写进新目录，
    // 或批量缩小后已攒够的图要继续等下一批。该入口属于 UI/配置路径，同步等待可接受；
    // 采集 append 路径始终不等待写盘。
    const bool changed = next.enabled != m_settings.enabled
                         || next.directory != m_settings.directory
                         || next.batchSize != m_settings.batchSize;
    const bool hasBuffered = !m_pending.isEmpty() || !m_queue.empty()
                             || m_workerState != WorkerState::Idle;
    if (changed && hasBuffered) {
        m_settingsChanging = true;
        if (!m_pending.isEmpty())
            enqueuePendingLocked();
        requestRetryLocked();
        QString why;
        const bool ok = waitForWritesLocked(lock, &why);
        m_settingsChanging = false;
        if (!ok) {
            if (error) *error = QStringLiteral("切换采集策略前写入当前批次失败：%1").arg(why);
            return false;
        }
    }

    m_settings = next;
    persistSettings();
    return true;
}

bool LargeFileImageStore::enabled() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_settings.enabled;
}

int LargeFileImageStore::pendingCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return pendingCountLocked();
}

QString LargeFileImageStore::lastWriteError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastWriteError;
}

void LargeFileImageStore::setBatchSeqForTest(int seq)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_batchSeq = qBound(0, seq, 9999);
}

void LargeFileImageStore::setPreRenameHookForTest(
    std::function<void(const QString &finalPath)> hook)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_preRenameHookForTest = std::move(hook);
}

void LargeFileImageStore::persistSettings() const
{
    std::lock_guard<std::mutex> persistLock(m_persistMutex);
    QSettings s;
    s.setValue(QStringLiteral("acq/largeFileEnabled"), m_settings.enabled);
    s.setValue(QStringLiteral("acq/largeFileDirectory"), m_settings.directory);
    s.setValue(QStringLiteral("acq/largeFileBatchSize"), m_settings.batchSize);
    s.setValue(QStringLiteral("acq/largeFileBatchSeq"), m_batchSeq);
}

void LargeFileImageStore::persistBatchSeq(int seq) const
{
    std::lock_guard<std::mutex> persistLock(m_persistMutex);
    QSettings().setValue(QStringLiteral("acq/largeFileBatchSeq"), seq);
}

void LargeFileImageStore::enqueuePendingLocked()
{
    if (m_pending.isEmpty())
        return;
    WriteJob job;
    job.bytes = m_pendingBytes;
    job.directory = m_settings.directory;
    job.entries = std::move(m_pending);
    m_pending.clear();
    m_pendingBytes = 0;
    m_queuedBytes += job.bytes;
    m_queuedEntries += job.entries.size();
    m_queue.push_back(std::move(job));
    m_wakeCv.notify_one();
}

void LargeFileImageStore::requestRetryLocked()
{
    if (m_workerState == WorkerState::Failed && !m_retryRequested) {
        m_retryRequested = true;
        m_wakeCv.notify_one();
    }
}

bool LargeFileImageStore::waitForWritesLocked(std::unique_lock<std::mutex> &lock, QString *error)
{
    for (;;) {
        // 失败且本次重试令牌已被消费：后台停在失败态等待下一次显式重试
        if (m_workerState == WorkerState::Failed && !m_retryRequested) {
            if (error) *error = m_lastWriteError;
            return false;
        }
        if (m_queue.empty() && m_workerState != WorkerState::Writing)
            return true;
        m_doneCv.wait(lock);
    }
}

bool LargeFileImageStore::append(const cv::Mat &image, const QString &sourceName,
                                 QString *batchFile, QString *error)
{
    if (batchFile) batchFile->clear();
    if (image.empty()) {
        if (error) *error = QStringLiteral("图像为空");
        return false;
    }
    if (image.depth() != CV_8U) {
        if (error) *error = QStringLiteral("大文件存图只支持 8 位图像（当前 depth=%1）")
                                .arg(image.depth());
        return false;
    }
    if (image.channels() != 1 && image.channels() != 3 && image.channels() != 4) {
        if (error) *error = QStringLiteral("大文件存图只支持 1/3/4 通道（当前 %1）")
                                .arg(image.channels());
        return false;
    }
    if (!enabled()) {
        if (error) *error = QStringLiteral("大文件存图未启用");
        return false;
    }
    const QString entryName = sourceName.isEmpty() ? QStringLiteral("image") : sourceName;
    if (entryName.toUtf8().size() > kMaxNameBytes) {
        if (error) *error = QStringLiteral("图像名称超过 4096 字节上限（读侧同限，超限批次无法解包）");
        return false;
    }
    // 先按输入矩阵计算字节数并校验上限，再 clone：异常大图不会先白分配一份再被拒绝。
    // 保留变量名 ownedBytes 供 ui_guards 源码守卫核对单张上限检查。
    const qint64 ownedBytes =
        static_cast<qint64>(image.total()) * static_cast<qint64>(image.elemSize());
    if (ownedBytes > kMaxEntryBytes) {
        if (error) *error = QStringLiteral("单张图像超过 %1 MB 上限（读侧同限，超限批次无法解包）")
                                .arg(kMaxEntryBytes / (1024 * 1024));
        return false;
    }
    // 采集侧不做 PNG 压缩/磁盘写（5MP 最坏情况编码数百 ms，会直接卡采集线程）：只克隆原始像素入批，
    // PNG 编码推迟到 extractBatch，磁盘写交给后台线程。clone 同时保证连续布局且内存归本对象所有。
    cv::Mat owned;
    try {
        owned = image.clone();
    } catch (const cv::Exception &) {
        if (error) *error = QStringLiteral("图像内存拷贝失败（内存不足？）");
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_settings.enabled) {
        if (error) *error = QStringLiteral("大文件存图未启用");
        return false;
    }
    if (m_settingsChanging) {
        if (error) *error = QStringLiteral("大文件存图设置正在切换，未接收新图像");
        return false;
    }
    // OP-072：后台落盘失败后失败批次保留队首待重试；此间拒绝新图（不阻塞等待磁盘），
    // 同时触发一次后台重试，恢复后下张即可继续接收，避免持续失败时待写内存无限增长。
    if (m_workerState == WorkerState::Failed) {
        requestRetryLocked();
        if (error) {
            *error = QStringLiteral("待写批次尚未落盘（%1 张），未接收新图像：%2")
                         .arg(pendingCountLocked())
                         .arg(m_lastWriteError);
        }
        return false;
    }

    const int outstandingBatches =
        static_cast<int>(m_queue.size()) + (m_workerState == WorkerState::Writing ? 1 : 0);
    // 当前累积批次已满/再加本张会超过单批预算：先交给后台，再收本张（不等待写盘完成）。
    const bool pendingOverflowBeforeAdd =
        !m_pending.isEmpty()
        && (m_pending.size() >= m_settings.batchSize
            || m_pendingBytes + ownedBytes > kMaxPendingBytes);
    if (pendingOverflowBeforeAdd) {
        if (outstandingBatches >= kMaxOutstandingBatches) {
            if (error) {
                *error = QStringLiteral("后台落盘队列已满（%1 批积压），未接收新图像")
                             .arg(outstandingBatches);
            }
            return false;
        }
        enqueuePendingLocked();
    }

    const qint64 projectedPendingBytes = m_pendingBytes + ownedBytes;
    const bool willTriggerBatch =
        m_pending.size() + 1 >= m_settings.batchSize
        || projectedPendingBytes >= kMaxPendingBytes;
    // 总内存预算：累积批次 + 排队/在写 + 本张；超限说明后台落盘跟不上，拒绝而非无限堆积。
    if (m_pendingBytes + m_queuedBytes + ownedBytes > kMaxBufferedBytes) {
        if (error) {
            *error = QStringLiteral("待写批次内存超过上限（后台落盘尚未跟上），未接收新图像（当前待写 %1 张）")
                         .arg(pendingCountLocked());
        }
        return false;
    }
    if (willTriggerBatch) {
        const int outstandingAfterPrev =
            static_cast<int>(m_queue.size()) + (m_workerState == WorkerState::Writing ? 1 : 0);
        if (outstandingAfterPrev >= kMaxOutstandingBatches) {
            if (error) {
                *error = QStringLiteral("后台落盘队列已满（%1 批积压），未接收新图像")
                             .arg(outstandingAfterPrev);
            }
            return false;
        }
    }

    LargeImageEntry entry;
    entry.name = entryName;
    entry.image = owned;
    m_pending.append(std::move(entry));
    m_pendingBytes = projectedPendingBytes;

    if (willTriggerBatch)
        enqueuePendingLocked();
    return true;
}

QString LargeFileImageStore::failureMessage(const QString &why)
{
    return QStringLiteral("大文件存图失败：%1").arg(why);
}

LargeFileImageStore::FlushResult LargeFileImageStore::flush(QString *error)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const bool hadData = !m_pending.isEmpty() || !m_queue.empty()
                         || m_workerState == WorkerState::Writing;
    if (!hadData) {
        if (error) error->clear();
        return FlushResult::NothingToFlush;
    }
    if (!m_pending.isEmpty())
        enqueuePendingLocked();
    requestRetryLocked();
    QString why;
    if (!waitForWritesLocked(lock, &why)) {
        if (error) *error = why;
        return FlushResult::Failed;
    }
    if (error) error->clear();
    return FlushResult::Written;
}

void LargeFileImageStore::writerLoop()
{
    for (;;) {
        WriteJob job;
        int startSeq = 0;
        std::function<void(const QString &)> hook;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wakeCv.wait(lock, [this]() {
                return m_stop
                       || (!m_queue.empty()
                           && (m_workerState != WorkerState::Failed || m_retryRequested));
            });
            if (m_stop)
                return;
            m_retryRequested = false;
            job = std::move(m_queue.front());
            m_queue.pop_front();
            m_workerState = WorkerState::Writing;
            startSeq = m_batchSeq;
            hook = m_preRenameHookForTest;
        }

        // 磁盘 I/O 在锁外执行：不阻塞采集 append 与 UI settings/pendingCount 查询。
        QString outPath, why;
        int nextSeq = startSeq;
        const bool ok = writeJob(job, startSeq, hook, &outPath, &why, &nextSeq);
        if (ok) {
            // 先提交内存序号，再持久化：避免设置保存与后台序号保存交错时把旧序号写回磁盘。
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_batchSeq = nextSeq;
            }
            persistBatchSeq(nextSeq);
        }

        bool logFailure = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (ok) {
                m_queuedBytes -= job.bytes;
                m_queuedEntries -= job.entries.size();
                m_lastWriteError.clear();
                m_workerState = WorkerState::Idle;
            } else {
                m_batchSeq = nextSeq;
                // 失败批次保留队首：不丢图、保持批次顺序；后续由显式 flush / append 拒绝时触发重试。
                m_queue.push_front(std::move(job));
                m_lastWriteError = why;
                m_workerState = WorkerState::Failed;
                logFailure = true;
            }
            m_doneCv.notify_all();
        }
        if (logFailure)
            qWarning() << "LargeFileImageStore background write failed:" << why;
    }
}

bool LargeFileImageStore::writeJob(const WriteJob &job, int startSeq,
                                   const std::function<void(const QString &)> &hook,
                                   QString *outPath, QString *error, int *nextSeq)
{
    int seq = startSeq;
    // 任何退出路径（含失败/改名冲突消耗序号）都把本地推进后的序号带回给调用方。
    struct SeqScope {
        const int &seq;
        int *out;
        ~SeqScope() { if (out) *out = seq; }
    } seqScope{seq, nextSeq};

    if (job.entries.isEmpty())
        return true;
    const QString dir = job.directory.trimmed();
    if (dir.isEmpty()) {
        if (error) *error = QStringLiteral("未设置大文件存图路径");
        return false;
    }
    if (!QDir().mkpath(dir)) {
        if (error) *error = VmSharedText::mkdirFailed(dir);
        return false;
    }

    // OP-072：同秒同名冲突（残留 .dat、QSettings 序号回退或两实例共用目录）时
    // 写前跳过已占用的序号；一个时间戳内 10000 个序号全占满则明确报因，不覆盖旧批次。
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    const auto pickFreePath = [&]() -> QString {
        for (int attempt = 0; attempt < 10000; ++attempt) {
            const QString fileName = QStringLiteral("vmbatch_%1_%2.dat")
                                         .arg(stamp)
                                         .arg(seq, 4, 10, QLatin1Char('0'));
            const QString candidate = QDir(dir).filePath(fileName);
            if (!QFileInfo::exists(candidate))
                return candidate;
            seq = (seq + 1) % 10000;
        }
        return QString();
    };
    QString finalPath = pickFreePath();
    if (finalPath.isEmpty()) {
        if (error) {
            *error = QStringLiteral("同秒批次文件序号已占满，无法生成不冲突的批次路径：%1").arg(dir);
        }
        return false;
    }
    // OP-072：临时文件带 PID+序号，避免两个实例共用目录时先互相覆盖 .tmp 再抢改名。
    const quint64 tmpSeq = s_tmpCounter.fetch_add(1) + 1;
    const QString tmpPath = finalPath + QStringLiteral(".%1.%2.tmp")
                                            .arg(QCoreApplication::applicationPid())
                                            .arg(static_cast<qulonglong>(tmpSeq));

    QFile file(tmpPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("无法写入临时文件：%1").arg(tmpPath);
        return false;
    }
    // VFPIMG03：小端自描述头 + 原始像素 + 文件尾 CRC32（覆盖 magic/count/全部条目）。
    quint32 crc = 0xFFFFFFFFu;
    bool streamOk = true;
    QString why;
    const auto writeRaw = [&](const void *data, qint64 bytes, bool hash) -> bool {
        if (!streamOk)
            return false;
        const char *p = static_cast<const char *>(data);
        qint64 done = 0;
        while (done < bytes) {
            const qint64 n = file.write(p + done, bytes - done);
            if (n <= 0) {
                streamOk = false;
                return false;
            }
            done += n;
        }
        if (hash)
            crc = crc32Update(crc, data, bytes);
        return true;
    };
    const auto writeU32 = [&](quint32 value) -> bool {
        uchar bytes[4];
        encodeU32(value, bytes);
        return writeRaw(bytes, 4, true);
    };
    const auto writeI32 = [&](qint32 value) -> bool {
        return writeU32(static_cast<quint32>(value));
    };

    streamOk = writeRaw(kMagic, 8, true) && writeU32(static_cast<quint32>(job.entries.size()));
    for (const LargeImageEntry &e : job.entries) {
        if (!streamOk)
            break;
        // 原始像素 + 自描述头（行/列/类型）；append 保证连续、8 位、1/3/4 通道。
        const QByteArray name = e.name.toUtf8();
        if (name.size() > kMaxNameBytes) {
            streamOk = false;
            why = QStringLiteral("图像名称超过 4096 字节上限");
            break;
        }
        const qint64 bytes =
            static_cast<qint64>(e.image.total()) * static_cast<qint64>(e.image.elemSize());
        if (!e.image.isContinuous() || e.image.rows <= 0 || e.image.cols <= 0
            || bytes <= 0 || bytes > kMaxEntryBytes) {
            streamOk = false;
            why = QStringLiteral("批次内含非法图像（非连续/空图/超过单张上限）");
            break;
        }
        if (!writeU32(static_cast<quint32>(name.size()))
            || (name.size() > 0 && !writeRaw(name.constData(), name.size(), true))
            || !writeI32(static_cast<qint32>(e.image.rows))
            || !writeI32(static_cast<qint32>(e.image.cols))
            || !writeI32(static_cast<qint32>(e.image.type()))
            || !writeRaw(e.image.data, bytes, true)) {
            break;
        }
    }
    if (streamOk) {
        uchar trailer[4];
        encodeU32(crc ^ 0xFFFFFFFFu, trailer);
        writeRaw(trailer, 4, false);   // 校验字段自身不参与 CRC
    }
    const bool flushOk = file.flush();
    const bool closeOk = file.error() == QFileDevice::NoError;   // flush/close 任一阶段出错都留码
    file.close();
    const bool writeOk = streamOk && flushOk && closeOk
                         && file.error() == QFileDevice::NoError;
    if (!writeOk) {
        QFile::remove(tmpPath);
        if (error) {
            *error = why.isEmpty()
                         ? QStringLiteral("写入批次文件失败（磁盘空间不足？）：%1").arg(tmpPath)
                         : why;
        }
        return false;
    }
    // 临时文件 + 原子改名：中途失败不会留下半个 .dat 让人误以为数据完整。
    // OP-072：探测空闲序号与 rename 之间存在竞态（另一实例刚好占名），此时不丢已写好的批次，
    // 跳过被抢占序号后重试 rename；非占名类失败仍立即报因。
    bool renamed = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (hook)
            hook(finalPath);
        if (QFile::rename(tmpPath, finalPath)) {
            renamed = true;
            break;
        }
        if (!QFileInfo::exists(finalPath)) {
            QFile::remove(tmpPath);
            if (error) *error = QStringLiteral("批次文件改名失败：%1").arg(finalPath);
            return false;
        }
        seq = (seq + 1) % 10000;
        const QString nextPath = pickFreePath();
        if (nextPath.isEmpty()) {
            QFile::remove(tmpPath);
            if (error) {
                *error = QStringLiteral("同秒批次文件序号已占满，无法生成不冲突的批次路径：%1").arg(dir);
            }
            return false;
        }
        finalPath = nextPath;
    }
    if (!renamed) {
        QFile::remove(tmpPath);
        if (error) {
            *error = QStringLiteral("批次文件改名失败：并发占名重试次数已用尽：%1").arg(finalPath);
        }
        return false;
    }

    // P10 修复：加载端把序号钳在 [0,9999]，写出端取模同域。
    seq = (seq + 1) % 10000;
    if (outPath) *outPath = finalPath;
    return true;
}

bool LargeFileImageStore::readBatch(const QString &path, QVector<LargeImageEntry> *entries,
                                    QString *error)
{
    if (entries) entries->clear();
    BatchReader reader;
    QString why;
    if (!reader.open(path, &why)) {
        if (error) *error = why;
        return false;
    }
    QVector<LargeImageEntry> result;
    result.reserve(reader.count());
    for (int i = 0; i < reader.count(); ++i) {
        LargeImageEntry entry;
        if (!reader.nextEntry(&entry, &why)) {
            if (error) *error = why;
            return false;
        }
        result.append(std::move(entry));
    }
    if (!reader.finish(true, &why)) {
        if (error) *error = why;
        return false;
    }
    if (entries) *entries = std::move(result);
    return true;
}

bool LargeFileImageStore::readBatchNames(const QString &path, QStringList *names, QString *error)
{
    if (names) names->clear();
    BatchReader reader;
    QString why;
    if (!reader.open(path, &why)) {
        if (error) *error = why;
        return false;
    }
    QStringList result;
    if (!reader.scan(false, &result, &why)) {
        if (error) *error = why;
        return false;
    }
    if (names) *names = result;
    return true;
}

int LargeFileImageStore::extractBatch(const QString &path, const QString &outDir, QString *error,
                                      const std::function<bool(int done, int total)> &progress)
{
    if (error) error->clear();
    // 第一遍只做结构/尺寸/CRC 校验（V3 顺序读像素算 CRC），确认批次完整后才写出任何 PNG，
    // 避免损坏/截断批次留下半套解包结果；v1/v2 只跳读头部，几乎零成本。
    BatchReader validator;
    QString why;
    if (!validator.open(path, &why) || !validator.scan(true, nullptr, &why)) {
        if (error) *error = why;
        return 0;
    }
    if (!QDir().mkpath(outDir)) {
        if (error) *error = QStringLiteral("无法创建输出目录：%1").arg(outDir);
        return 0;
    }
    BatchReader reader;
    if (!reader.open(path, &why)) {
        if (error) *error = why;
        return 0;
    }
    const int total = reader.count();
    int written = 0;
    for (int i = 0; i < total; ++i) {
        if (progress && !progress(i, total)) {
            if (error) *error = QStringLiteral("用户取消解包（已写出 %1 张）").arg(written);
            return written;
        }
        LargeImageEntry entry;
        if (!reader.nextEntry(&entry, &why)) {
            if (error) *error = why;
            return written;
        }
        // 只取文件名部分，防止条目的名称里带路径穿越
        QString base = QFileInfo(entry.name).fileName();
        if (base.isEmpty())
            base = QStringLiteral("image");
        const QString outPath = QDir(outDir).filePath(
            QStringLiteral("%1_%2.png").arg(i + 1, 4, 10, QLatin1Char('0')).arg(base));
        // 压缩在解包侧做（采集侧只写原始像素）：这里按需编码 PNG。
        std::vector<uchar> png;
        try {
            if (!cv::imencode(".png", entry.image, png)) {
                if (error) *error = QStringLiteral("PNG 编码失败：%1").arg(outPath);
                return written;
            }
        } catch (const cv::Exception &) {
            if (error) *error = QStringLiteral("PNG 编码异常：%1").arg(outPath);
            return written;
        }
        const QByteArray pngData(reinterpret_cast<const char *>(png.data()), int(png.size()));
        // OP-081：QSaveFile 原子写，写入/提交失败保留既有 PNG 不留下半张。
        QSaveFile out(outPath);
        if (!out.open(QIODevice::WriteOnly)) {
            if (error)
                *error = QStringLiteral("解包写出失败：%1（%2）").arg(outPath, out.errorString());
            return written;
        }
        if (out.write(pngData) != pngData.size()) {
            const QString failWhy = out.errorString();
            out.cancelWriting();
            if (error)
                *error = QStringLiteral("解包写出失败：%1（%2）").arg(outPath, failWhy);
            return written;
        }
        if (!out.commit()) {
            const QString failWhy = out.errorString();
            if (error)
                *error = QStringLiteral("解包写出失败：%1（%2）").arg(outPath, failWhy);
            return written;
        }
        ++written;
    }
    if (!reader.finish(true, &why)) {
        if (error) *error = why;
        return written;
    }
    return written;
}
