#include "DnnNetCache.h"

#include <QHash>
#include <QMutexLocker>
#include <QFileInfo>
#include <QDir>

namespace {

QMutex &mapMutex()
{
    static QMutex m;
    return m;
}

QHash<QString, std::shared_ptr<DnnNetEntry>> &table()
{
    static QHash<QString, std::shared_ptr<DnnNetEntry>> t;
    return t;
}

DnnNetCache::InjectionHook &injectionHook()
{
    static DnnNetCache::InjectionHook h;
    return h;
}

DnnNetCache::ReadyHook &readyHook()
{
    static DnnNetCache::ReadyHook h;
    return h;
}

/// 键：真实落点 + mtime + 文件大小 + 后端。同 mtime 换文件（Copy-Item 保留时间戳）时
/// 仍会各缓存一份，避免旧模型被静默沿用。
QString cacheKey(const QString &absPath, qint64 mtime, qint64 sizeBytes, bool useOpenCL)
{
    // realpath（r19 P2 复核）：注释说"真实落点"，实现却是 cleanPath——联接/别名会各缓存一份。
    const QString canonical = QFileInfo(absPath).canonicalFilePath();
    const QString norm = canonical.isEmpty() ? QDir::cleanPath(absPath) : canonical;
    // backend 入键（r19 P2 复核）：两个节点同路径不同后端时，先加载者会赢。
    return norm + QLatin1Char('|') + QString::number(mtime) + QLatin1Char('|')
           + QString::number(sizeBytes) + QLatin1Char('|')
           + (useOpenCL ? QStringLiteral("ocl") : QStringLiteral("cpu"));
}

}   // namespace

void DnnNetCache::setInjectionHook(InjectionHook hook)
{
    QMutexLocker locker(&mapMutex());
    injectionHook() = std::move(hook);
}

void DnnNetCache::setReadyHook(ReadyHook hook)
{
    QMutexLocker locker(&mapMutex());
    readyHook() = std::move(hook);
}

std::shared_ptr<DnnNetEntry> DnnNetCache::acquire(const QString &absPath, bool useOpenCL,
                                                  QString *error)
{
    if (error)
        error->clear();
    const QString path = absPath.trimmed();
    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("模型路径为空");
        return {};
    }

    std::shared_ptr<DnnNetEntry> result;
    {
    QMutexLocker locker(&mapMutex());
    InjectionHook inj = injectionHook();

    const QFileInfo fi(path);
    const qint64 mtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0;
    const qint64 sizeBytes = fi.exists() ? fi.size() : 0;
    const QString key = cacheKey(path, mtime, sizeBytes, useOpenCL);

    QHash<QString, std::shared_ptr<DnnNetEntry>>::iterator it = table().find(key);
    if (it != table().end())
        return it.value();

    // 加载（持 map 锁：加载是冷路径，简单优先；条目内的 mutex 另有作用域）
    std::shared_ptr<DnnNetEntry> entry(new DnnNetEntry());
    entry->absPath = path;
    entry->mtime = mtime;

    if (inj) {
        // 测试注入：跳过磁盘与空值检查（注入方知道自己在做什么）
        entry->net = inj(path);
        entry->backend = useOpenCL ? 1 : 0;
    } else {
        if (!fi.exists()) {
            if (error)
                *error = QStringLiteral("模型文件不存在：%1").arg(path);
            return {};
        }
        try {
            // OpenCV 用窄字符打开文件，Windows 上须给本地代码页；给 UTF-8 时中文路径打不开
            entry->net = cv::dnn::readNetFromONNX(path.toLocal8Bit().toStdString());
        } catch (const std::exception &e) {
            if (error)
                *error = QStringLiteral("ONNX 模型读取异常：%1").arg(QString::fromUtf8(e.what()));
            return {};
        } catch (...) {
            if (error)
                *error = QStringLiteral("ONNX 模型读取异常：%1").arg(path);
            return {};
        }
        if (entry->net.empty()) {
            if (error)
                *error = QStringLiteral("ONNX 模型加载失败：%1").arg(path);
            return {};
        }
        // 后端只在这里设一次（P1-9：原先每帧 setPreferable*，既浪费又与 forward 并发）
        entry->net.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
        entry->net.setPreferableTarget(useOpenCL ? cv::dnn::DNN_TARGET_OPENCL
                                                 : cv::dnn::DNN_TARGET_CPU);
        entry->backend = useOpenCL ? 1 : 0;
    }

    result = entry;

    // 同路径换文件：把旧 mtime 的条目摘掉（否则模型残留、内存随换型增长）。
    // OP-072：只摘同后端条目——键含 backend 正是为了让同路径的 CPU/OpenCL 两节点各缓存一份，
    // 若按路径无条件摘除，两个后端会互相淘汰、每帧重载模型。
    for (QHash<QString, std::shared_ptr<DnnNetEntry>>::iterator it = table().begin();
         it != table().end();) {
        if (it.value() && it.value()->absPath == path
            && it.value()->backend == entry->backend && it.key() != key)
            it = table().erase(it);
        else
            ++it;
    }
    table().insert(key, entry);

    // 条目上限（r19 P2 复核）：旧缓存有 10 条上限，这里原来无界。只淘汰**没人在用**的
    // 条目（use_count()==1 表示除表之外无人持有），避免把正在推理的模型摘掉。
    constexpr int kMaxEntries = 8;
    if (table().size() > kMaxEntries) {
        for (QHash<QString, std::shared_ptr<DnnNetEntry>>::iterator i = table().begin();
             i != table().end() && table().size() > kMaxEntries;) {
            if (i.key() != key && i.value().use_count() == 1)
                i = table().erase(i);
            else
                ++i;
        }
    }
    }   // AH9g：map 锁到此释放，下面钩子回调放到锁外

    // AH9g：ReadyHook 可能回调 size()/clear()/acquire()，在锁内调用会自锁非递归 mapMutex。
    ReadyHook ready = readyHook();
    if (ready && result)
        ready(path, result->net);
    return result;
}

QString DnnNetCache::textLoadFailed()
{
    return QStringLiteral("ONNX 模型加载失败");
}

void DnnNetCache::clear()
{
    QMutexLocker locker(&mapMutex());
    table().clear();
}

int DnnNetCache::size()
{
    QMutexLocker locker(&mapMutex());
    return int(table().size());
}
