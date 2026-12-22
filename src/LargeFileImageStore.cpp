#include "LargeFileImageStore.h"
#include "VmSharedText.h"
#include "SessionManager.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <QMutexLocker>
#include <atomic>
#include <cstring>
#include <opencv2/imgcodecs.hpp>

namespace {
constexpr char kMagic[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '2'};   // v2：条目为原始像素
constexpr int kMaxEntries = 100000;   ///< 防坏文件：条目数上界
constexpr int kMaxEntryBytes = 64 * 1024 * 1024;  ///< 单张原始像素上界，防坏文件声明超大长度触发巨量分配
/// 单批内存预算：batchSize 可能被设成很大（现场常见 1000+），5MP 彩色原始图单张 15MB，
/// 只按张数攒批会把内存吃光。超过预算就提前落盘（批次文件略小，但不会 OOM）。
constexpr qint64 kMaxPendingBytes = 256LL * 1024 * 1024;
/// 临时文件序号：进程内唯一，配合 PID 避免多进程共享目录时互写同一个 .tmp。
std::atomic<quint64> s_tmpCounter{0};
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
}

LargeFileImageStore *LargeFileImageStore::instance()
{
    static LargeFileImageStore s_store;
    return &s_store;
}

LargeFileImageStore::Settings LargeFileImageStore::settings() const
{
    QMutexLocker locker(&m_mutex);
    return m_settings;
}

bool LargeFileImageStore::setSettings(const Settings &settings, QString *error)
{
    // OP-083：采集落盘配置属于工程配置，写操作闸/只读角色下拒绝（启动时读配置不走本入口）。
    // VM 4.4 对标：运行开关归操作员，采集/存图配置归工程配置。
    SessionManager *session = SessionManager::instance();
    if (!session->writeGateRefusal().isEmpty()
        || (session->isLoggedIn() && !session->canEditScheme())) {
        if (error)
            *error = QStringLiteral("当前为只读/写保护状态或无方案编辑权限，禁止修改大文件存图设置");
        return false;
    }
    QMutexLocker locker(&m_mutex);
    Settings next = settings;
    next.batchSize = qBound(1, next.batchSize, 10000);
    next.directory = next.directory.trimmed();
    if (next.enabled && next.directory.isEmpty()) {
        if (error) *error = QStringLiteral("启用大文件存图前需设置保存路径");
        return false;
    }

    // 目录/批量变化前先把未满批次落盘：否则旧目录的图会被写进新目录，
    // 或批量缩小后已攒够的图要继续等下一批。
    if (!m_pending.isEmpty()) {
        const bool dirChanged = next.directory != m_settings.directory;
        // 开关由启用切到关闭也必须先落盘：此前漏判 enabled，关闭开关后待写图滞留在内存，
        // 进程退出即丢失（与头文件“路径/批量/开关变化前先把未满批次落盘”的契约不符）。
        const bool disabling = m_settings.enabled && !next.enabled;
        const bool needFlush = dirChanged || disabling || m_pending.size() >= next.batchSize;
        if (needFlush) {
            QString why;
            if (!writePendingBatchLocked(nullptr, &why)) {
                if (error) *error = QStringLiteral("切换采集策略前写入当前批次失败：%1").arg(why);
                return false;
            }
        }
    }

    m_settings = next;
    persistSettings();
    return true;
}

bool LargeFileImageStore::enabled() const
{
    QMutexLocker locker(&m_mutex);
    return m_settings.enabled;
}

int LargeFileImageStore::pendingCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_pending.size();
}

void LargeFileImageStore::setBatchSeqForTest(int seq)
{
    QMutexLocker locker(&m_mutex);
    m_batchSeq = qBound(0, seq, 9999);
}

void LargeFileImageStore::setPreRenameHookForTest(
    std::function<void(const QString &finalPath)> hook)
{
    QMutexLocker locker(&m_mutex);
    m_preRenameHookForTest = std::move(hook);
}

void LargeFileImageStore::persistSettings() const
{
    QSettings s;
    s.setValue(QStringLiteral("acq/largeFileEnabled"), m_settings.enabled);
    s.setValue(QStringLiteral("acq/largeFileDirectory"), m_settings.directory);
    s.setValue(QStringLiteral("acq/largeFileBatchSize"), m_settings.batchSize);
    s.setValue(QStringLiteral("acq/largeFileBatchSeq"), m_batchSeq);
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
    // 采集侧不做 PNG 压缩（5MP 最坏情况数百 ms，会直接卡采集线程）：只克隆原始像素入批，
    // PNG 编码推迟到 extractBatch。clone 同时保证连续布局且内存归本对象所有。
    cv::Mat owned = image.clone();
    const qint64 ownedBytes =
        static_cast<qint64>(owned.total()) * static_cast<qint64>(owned.elemSize());
    if (ownedBytes > kMaxEntryBytes) {
        if (error) *error = QStringLiteral("单张图像超过 %1 MB 上限（读侧同限，超限批次无法解包）")
                                .arg(kMaxEntryBytes / (1024 * 1024));
        return false;
    }

    QMutexLocker locker(&m_mutex);
    if (!m_settings.enabled) {
        if (error) *error = QStringLiteral("大文件存图未启用");
        return false;
    }
    LargeImageEntry entry;
    entry.name = sourceName.isEmpty() ? QStringLiteral("image") : sourceName;
    entry.image = owned;

    // OP-072：上次落盘失败后旧待写批次仍保留重试；若它已经达到批量张数或再加本张就超过
    // 256MB 预算，先尝试落盘，失败则拒绝接收新图（旧批次不丢、内存不再随持续失败增长）。
    const bool pendingWouldOverflow =
        m_pending.size() >= m_settings.batchSize
        || m_pendingBytes + ownedBytes > kMaxPendingBytes;
    if (!m_pending.isEmpty() && pendingWouldOverflow) {
        QString why;
        if (!writePendingBatchLocked(nullptr, &why)) {
            if (error) {
                *error = QStringLiteral("待写批次尚未落盘（%1 张/%2 字节），未接收新图像：%3")
                             .arg(m_pending.size())
                             .arg(m_pendingBytes)
                             .arg(why);
            }
            return false;
        }
    }

    m_pending.append(entry);
    m_pendingBytes += ownedBytes;

    if (m_pending.size() >= m_settings.batchSize || m_pendingBytes >= kMaxPendingBytes) {
        QString path, why;
        if (!writePendingBatchLocked(&path, &why)) {
            if (error) *error = why;
            return false;
        }
        if (batchFile) *batchFile = path;
    }
    return true;
}

QString LargeFileImageStore::failureMessage(const QString &why)
{
    return QStringLiteral("大文件存图失败：%1").arg(why);
}

LargeFileImageStore::FlushResult LargeFileImageStore::flush(QString *error)
{
    QMutexLocker locker(&m_mutex);
    if (m_pending.isEmpty())
        return FlushResult::NothingToFlush;
    QString path, why;
    if (!writePendingBatchLocked(&path, &why)) {
        if (error) *error = why;
        return FlushResult::Failed;
    }
    return FlushResult::Written;
}

bool LargeFileImageStore::writePendingBatchLocked(QString *outPath, QString *error)
{
    if (m_pending.isEmpty())
        return true;
    const QString dir = m_settings.directory.trimmed();
    if (dir.isEmpty()) {
        if (error) *error = QStringLiteral("未设置大文件存图路径");
        return false;
    }
    if (!QDir().mkpath(dir)) {
        if (error) *error = VmSharedText::mkdirFailed(dir);
        return false;
    }

    // OP-072：同秒同名冲突（残留 .dat、QSettings 序号回退或两实例共用目录）时
    // Windows 上 QFile::rename 因目标已存在直接失败，且原实现不推进序号，重试会一直撞同一路径。
    // 写前先跳过已占用的序号；一个时间戳内 10000 个序号全占满则明确报因，不覆盖旧批次。
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    const auto pickFreePath = [&]() -> QString {
        for (int attempt = 0; attempt < 10000; ++attempt) {
            const QString fileName = QStringLiteral("vmbatch_%1_%2.dat")
                                         .arg(stamp)
                                         .arg(m_batchSeq, 4, 10, QLatin1Char('0'));
            const QString candidate = QDir(dir).filePath(fileName);
            if (!QFileInfo::exists(candidate))
                return candidate;
            m_batchSeq = (m_batchSeq + 1) % 10000;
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
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData(kMagic, 8);
    out << quint32(m_pending.size());
    for (const LargeImageEntry &e : m_pending) {
        // 原始像素 + 自描述头（行/列/类型）；append 保证连续、8 位、1/3/4 通道。
        const qint64 bytes =
            static_cast<qint64>(e.image.total()) * static_cast<qint64>(e.image.elemSize());
        out << e.name.toUtf8();
        out << qint32(e.image.rows) << qint32(e.image.cols) << qint32(e.image.type());
        out.writeRawData(reinterpret_cast<const char *>(e.image.data), int(bytes));
    }
    const bool streamOk = (out.status() == QDataStream::Ok);
    const bool flushOk = file.flush();
    const bool closeOk = file.error() == QFileDevice::NoError;   // flush/close 任一阶段出错都留码
    file.close();
    const bool writeOk = streamOk && flushOk && closeOk
                         && file.error() == QFileDevice::NoError;
    if (!writeOk) {
        QFile::remove(tmpPath);
        if (error) *error = QStringLiteral("写入批次文件失败（磁盘空间不足？）：%1").arg(tmpPath);
        return false;
    }
    // 临时文件 + 原子改名：中途失败不会留下半个 .dat 让人误以为数据完整。
    // OP-072：探测空闲序号与 rename 之间存在竞态（另一实例刚好占名），此时不丢已写好的批次，
    // 跳过被抢占序号后重试 rename；非占名类失败仍立即报因。
    bool renamed = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (m_preRenameHookForTest) {
            const auto hook = m_preRenameHookForTest;   // 锁内拷贝，避免回调期间被改
            hook(finalPath);
        }
        if (QFile::rename(tmpPath, finalPath)) {
            renamed = true;
            break;
        }
        if (!QFileInfo::exists(finalPath)) {
            QFile::remove(tmpPath);
            if (error) *error = QStringLiteral("批次文件改名失败：%1").arg(finalPath);
            return false;
        }
        m_batchSeq = (m_batchSeq + 1) % 10000;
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

    m_pending.clear();
    m_pendingBytes = 0;
    // P10 修复：加载端把序号钳在 [0,9999]，写出端取模同域；此前无限 ++ 写满 10000
    // 后重启回退到 9999，往返不一致（同秒落盘还可能撞名）。
    m_batchSeq = (m_batchSeq + 1) % 10000;
    // P10：序号即时落盘，重启同秒再写从下一个号起（不依赖用户改设置才 persist）
    QSettings().setValue(QStringLiteral("acq/largeFileBatchSeq"), m_batchSeq);
    if (outPath) *outPath = finalPath;
    return true;
}

bool LargeFileImageStore::readBatch(const QString &path, QVector<LargeImageEntry> *entries,
                                    QString *error)
{
    if (entries) entries->clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("无法打开文件：%1").arg(path);
        return false;
    }
    QDataStream in(&file);
    in.setByteOrder(QDataStream::LittleEndian);
    char magic[8] = {0};
    if (in.readRawData(magic, 8) != 8 || std::memcmp(magic, kMagic, 8) != 0) {
        if (error) *error = QStringLiteral("不是有效的大文件存图数据（文件头不匹配）");
        return false;
    }
    quint32 count = 0;
    in >> count;
    if (count > kMaxEntries) {
        if (error) *error = QStringLiteral("条目数异常（%1）").arg(count);
        return false;
    }
    QVector<LargeImageEntry> result;
    result.reserve(static_cast<int>(count));
    for (quint32 i = 0; i < count; ++i) {
        // P10：QByteArray 的 >> 会按文件里声明的长度直接分配，坏文件可让 4 字节长度
        // 声明成几 GB ⇒ 巨量分配/崩溃。读前先查长度上界（QByteArray 序列化 = quint32 + 数据）。
        auto readBounded = [&in](QByteArray *out, int limit) -> bool {
            quint32 len = 0;
            in >> len;
            if (in.status() != QDataStream::Ok || len > static_cast<quint32>(limit))
                return false;
            out->resize(static_cast<int>(len));
            if (len > 0 && in.readRawData(out->data(), static_cast<int>(len))
                               != static_cast<int>(len))
                return false;
            return true;
        };
        QByteArray name;
        if (!readBounded(&name, 4096)) {
            if (error) *error = QStringLiteral("第 %1 条名称损坏").arg(i + 1);
            return false;
        }
        qint32 rows = 0, cols = 0, type = 0;
        in >> rows >> cols >> type;
        if (in.status() != QDataStream::Ok || rows <= 0 || cols <= 0) {
            if (error) *error = QStringLiteral("第 %1 条图像头损坏").arg(i + 1);
            return false;
        }
        const int depth = CV_MAT_DEPTH(type);
        const int channels = CV_MAT_CN(type);
        if (depth != CV_8U || channels < 1 || channels > 4) {
            if (error) *error = QStringLiteral("第 %1 条图像类型不支持").arg(i + 1);
            return false;
        }
        const qint64 elemSize = CV_ELEM_SIZE(type);
        // 上界比较先除后乘：坏文件里的超大 rows/cols 不得把乘法溢出成一个小正数。
        if (qint64(cols) > kMaxEntryBytes / (qint64(rows) * elemSize)) {
            if (error) *error = QStringLiteral("第 %1 条超出大小上限").arg(i + 1);
            return false;
        }
        const qint64 bytes = qint64(rows) * qint64(cols) * elemSize;
        LargeImageEntry entry;
        entry.name = QString::fromUtf8(name);
        entry.image.create(rows, cols, type);
        if (in.readRawData(reinterpret_cast<char *>(entry.image.data), int(bytes))
            != int(bytes)) {
            if (error) *error = QStringLiteral("第 %1 条像素数据不完整").arg(i + 1);
            return false;
        }
        result.append(entry);
    }
    if (entries) *entries = result;
    return true;
}

int LargeFileImageStore::extractBatch(const QString &path, const QString &outDir, QString *error)
{
    QVector<LargeImageEntry> entries;
    if (!readBatch(path, &entries, error))
        return 0;
    if (!QDir().mkpath(outDir)) {
        if (error) *error = QStringLiteral("无法创建输出目录：%1").arg(outDir);
        return 0;
    }
    int written = 0;
    for (int i = 0; i < entries.size(); ++i) {
        // 只取文件名部分，防止条目的名称里带路径穿越
        QString base = QFileInfo(entries[i].name).fileName();
        if (base.isEmpty())
            base = QStringLiteral("image");
        const QString outPath = QDir(outDir).filePath(
            QStringLiteral("%1_%2.png").arg(i + 1, 4, 10, QLatin1Char('0')).arg(base));
        // 压缩在解包侧做（采集侧只写原始像素）：这里按需编码 PNG。
        std::vector<uchar> png;
        if (!cv::imencode(".png", entries[i].image, png)) {
            if (error) *error = QStringLiteral("PNG 编码失败：%1").arg(outPath);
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
            const QString why = out.errorString();
            out.cancelWriting();
            if (error)
                *error = QStringLiteral("解包写出失败：%1（%2）").arg(outPath, why);
            return written;
        }
        if (!out.commit()) {
            const QString why = out.errorString();
            if (error)
                *error = QStringLiteral("解包写出失败：%1（%2）").arg(outPath, why);
            return written;
        }
        ++written;
    }
    return written;
}
