#include "SavedImageLedger.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QThreadPool>

namespace {

constexpr int kPurgeBatch = 200;                       ///< 每批删除张数，批间放锁
constexpr qint64 kPurgeIntervalMs = 60LL * 60 * 1000;  ///< 后台清理最短间隔

QMutex &ledgerMutex()
{
    static QMutex mutex;
    return mutex;
}

QString ledgerDir(const QString &root)
{
    return QDir(root).filePath(QStringLiteral(".vfp_saved"));
}

QString dayFormat()
{
    return QStringLiteral("yyyyMMdd");
}

/// 登记文件名（不含扩展名）按日期升序，最旧的在前。
QStringList ledgerDays(const QString &root)
{
    QStringList days;
    const QStringList files = QDir(ledgerDir(root)).entryList(
        {QStringLiteral("*.lst")}, QDir::Files | QDir::Hidden, QDir::Name);
    for (const QString &file : files) {
        const QString day = file.chopped(4);
        if (QDate::fromString(day, dayFormat()).isValid())
            days << day;
    }
    return days;
}

/// 真实落点必须仍在保存目录内（防目录联接把删除引到别处）。
bool isInsideRoot(const QString &root, const QString &path)
{
    const QString realRoot = QFileInfo(root).canonicalFilePath();
    const QString realPath = QFileInfo(path).canonicalFilePath();
    if (realRoot.isEmpty() || realPath.isEmpty())
        return false;
    const QString prefix = realRoot.endsWith(QLatin1Char('/')) ? realRoot
                                                               : realRoot + QLatin1Char('/');
    return realPath.startsWith(prefix, Qt::CaseInsensitive);
}

/// 只收「生成日期目录」建的 yyyyMM / yyyyMMdd。当天目录和 OK/NG 目录不收：
/// 别的模块可能刚建好、正要往里写。
bool isExpiredDateDir(const QString &name)
{
    if (name == QDate::currentDate().toString(dayFormat()))
        return false;
    return QDate::fromString(name, dayFormat()).isValid()
        || (name.size() == 6 && QDate::fromString(name + QStringLiteral("01"), dayFormat()).isValid());
}

/// 删掉图片后顺手收掉空的日期目录；rmdir 对非空目录必然失败，不会误删。
void removeEmptyParents(const QString &root, const QString &path)
{
    const QString stop = QDir::cleanPath(QDir(root).absolutePath());
    QString dir = QFileInfo(path).absolutePath();
    while (dir.size() > stop.size() && dir.startsWith(stop, Qt::CaseInsensitive)) {
        if (!isExpiredDateDir(QFileInfo(dir).fileName()) || !QDir().rmdir(dir))
            return;
        dir = QFileInfo(dir).absolutePath();
    }
}

struct DayResult
{
    int removed = 0;      ///< 本次删除的图片
    bool changed = false; ///< 登记文件有推进（删除或剔除失效条目）
    bool hasMore = false; ///< 因到达上限/已够用而提前停下，后面还有条目
};

/// 处理一天的登记。调用者持锁。
DayResult consumeDay(const QString &root, const QString &day,
                     const std::function<bool()> &enough, int maxFiles)
{
    DayResult result;
    const QString ledgerPath = QDir(ledgerDir(root)).filePath(day + QStringLiteral(".lst"));
    QFile ledger(ledgerPath);
    if (!ledger.open(QIODevice::ReadOnly))
        return result;
    const QList<QByteArray> lines = ledger.readAll().split('\n');
    ledger.close();

    QByteArray kept;
    for (const QByteArray &line : lines) {
        if (line.isEmpty())
            continue;
        if (!result.hasMore && (result.removed >= maxFiles || (enough && enough())))
            result.hasMore = true;
        if (result.hasMore) {
            kept += line + '\n';
            continue;
        }
        const int tab1 = line.indexOf('\t');
        const int tab2 = tab1 < 0 ? -1 : line.indexOf('\t', tab1 + 1);
        if (tab2 < 0) {
            result.changed = true;   // 断电留下的半行：无法核对身份，只剔除登记、不删文件
            continue;
        }
        const qint64 size = line.left(tab1).toLongLong();
        const qint64 mtime = line.mid(tab1 + 1, tab2 - tab1 - 1).toLongLong();
        const QString path = QDir(root).filePath(QString::fromUtf8(line.mid(tab2 + 1)));
        const QFileInfo info(path);
        if (!info.isFile() || info.size() != size
            || info.lastModified().toMSecsSinceEpoch() != mtime || !isInsideRoot(root, path)) {
            result.changed = true;   // 已被删除、改动或移走：不再归本软件管理
            continue;
        }
        if (!QFile::remove(path)) {
            kept += line + '\n';     // 正被占用：留着下次再试
            continue;
        }
        ++result.removed;
        result.changed = true;
        removeEmptyParents(root, path);
    }

    if (!result.changed)
        return result;
    if (kept.isEmpty()) {
        QFile::remove(ledgerPath);
        return result;
    }
    QSaveFile rewritten(ledgerPath);
    if (rewritten.open(QIODevice::WriteOnly) && rewritten.write(kept) == kept.size())
        rewritten.commit();   // 失败时旧登记原样保留，已删的条目下次按"文件不存在"剔除
    return result;
}

} // namespace

bool SavedImageLedger::record(const QString &root, const QString &filePath, const QDate &day)
{
    const QFileInfo info(filePath);
    const QString relative = QDir(root).relativeFilePath(info.absoluteFilePath());
    if (!info.isFile() || QDir::isAbsolutePath(relative)
        || relative.startsWith(QStringLiteral("..")))
        return false;
    const QByteArray line = QByteArray::number(info.size()) + '\t'
        + QByteArray::number(info.lastModified().toMSecsSinceEpoch()) + '\t'
        + relative.toUtf8() + '\n';

    QMutexLocker locker(&ledgerMutex());
    if (!QDir().mkpath(ledgerDir(root)))
        return false;
    QFile ledger(QDir(ledgerDir(root)).filePath(day.toString(dayFormat())
                                                + QStringLiteral(".lst")));
    return ledger.open(QIODevice::WriteOnly | QIODevice::Append)
        && ledger.write(line) == line.size() && ledger.flush();
}

int SavedImageLedger::purgeOlderThan(const QString &root, int maxDays, const QDate &today)
{
    if (maxDays <= 0)
        return 0;
    const QString oldestKept = today.addDays(-maxDays).toString(dayFormat());
    int removed = 0;
    for (const QString &day : ledgerDays(root)) {
        if (day >= oldestKept)
            break;
        DayResult step;
        do {
            QMutexLocker locker(&ledgerMutex());
            step = consumeDay(root, day, {}, kPurgeBatch);
            removed += step.removed;
        } while (step.hasMore && step.changed);
    }
    return removed;
}

int SavedImageLedger::reclaim(const QString &root, const std::function<bool()> &enough,
                              int maxFiles)
{
    int removed = 0;
    for (const QString &day : ledgerDays(root)) {
        if (removed >= maxFiles || enough())
            break;
        QMutexLocker locker(&ledgerMutex());
        removed += consumeDay(root, day, enough, maxFiles - removed).removed;
    }
    return removed;
}

void SavedImageLedger::schedulePurge(const QString &root, int maxDays)
{
    if (maxDays <= 0)
        return;
    static QMutex scheduleMutex;
    static QHash<QString, qint64> lastRuns;
    const QString key = QStringLiteral("%1|%2").arg(root).arg(maxDays);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    {
        QMutexLocker locker(&scheduleMutex);
        const auto it = lastRuns.constFind(key);
        if (it != lastRuns.cend() && now - it.value() < kPurgeIntervalMs)
            return;
        lastRuns.insert(key, now);
    }
    QThreadPool::globalInstance()->start([root, maxDays]() { purgeOlderThan(root, maxDays); });
}