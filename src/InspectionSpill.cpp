#include "InspectionSpill.h"
#include "AppDatabase.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QStringConverter>
#include <QTextStream>

namespace InspectionSpill {
namespace {

constexpr qint64 kMaxSpillBytes = 64LL * 1024 * 1024;

QMutex &spillMutex()
{
    static QMutex mutex;
    return mutex;
}

/// 追加前准备：建目录；超过上限先轮转成 .1（只留一份旧的）。
/// 轮转失败必须拒绝继续追加，否则上限形同虚设、兜底文件会被写爆。
bool prepareAppend(const QString &path, QString *error)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    const QFileInfo sfi(path);
    if (sfi.exists() && sfi.size() > kMaxSpillBytes) {
        const QString backup = path + QStringLiteral(".1");
        if (QFileInfo::exists(backup) && !QFile::remove(backup)) {
            if (error)
                *error = QStringLiteral("兜底文件轮转失败：旧备份 %1 无法删除（文件被占用或权限不足）")
                             .arg(backup);
            return false;
        }
        if (!QFile::rename(path, backup)) {
            if (error)
                *error = QStringLiteral("兜底文件轮转失败：%1 无法改名为 %2（文件被占用或权限不足）")
                             .arg(path, backup);
            return false;
        }
    }
    return true;
}

bool openForAppend(QFile &file, const QString &path, QString *error)
{
    if (!file.open(QIODevice::Append | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("兜底文件无法打开追加：%1（%2）").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool finishAppend(QFile &file, const QString &path, QString *error)
{
    const bool ok = (file.flush() && file.error() == QFileDevice::NoError);
    file.close();
    if (!ok) {
        if (error)
            *error = QStringLiteral("兜底文件写入/刷盘失败：%1（%2）").arg(path, file.errorString());
        return false;
    }
    return true;
}

} // namespace

QString filePath(const QString &dbPath)
{
    return QFileInfo(dbPath).absolutePath() + QStringLiteral("/inspection-spill.jsonl");
}

bool writeBatch(const QString &dbPath, const QList<InspectionRecord> &batch,
                QString *writtenPath, QString *error)
{
    if (error)
        error->clear();
    if (batch.isEmpty())
        return true;
    const QString path = filePath(dbPath);
    QMutexLocker<QMutex> lock(&spillMutex());
    if (!prepareAppend(path, error))
        return false;
    QFile f(path);
    if (!openForAppend(f, path, error))
        return false;
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    for (const InspectionRecord &r : batch) {
        // 走 QJsonDocument 做转义（换行/引号/反斜杠都交它，自己拼容易漏）
        QJsonObject obj;
        // J 复核：m_pendingResults 里的记录多为无效 QDateTime（正常写库由 DB 默认时间填），
        // 直接 toString 会得到空串——兜底文件号称可重放，却丢了每条的原时刻顺序。
        // 无效时退回当前 UTC，至少让 ts 非空、可按时间重放。
        const QDateTime stamp = r.timestamp.isValid()
            ? r.timestamp : QDateTime::currentDateTimeUtc();
        obj.insert(QStringLiteral("ts"), stamp.toString(Qt::ISODateWithMs));
        obj.insert(QStringLiteral("flow"), r.flowName);
        obj.insert(QStringLiteral("node"), r.nodeName);
        obj.insert(QStringLiteral("passed"), r.passed);
        obj.insert(QStringLiteral("value"), r.value);
        // 轮次身份只在真实轮次记录中出现；手工/局部记录缺省不写，重放时保持 NULL，
        // 不能因为 JSON 缺字段而被误补成某个通用 runId 或第 0 轮。
        if (!r.runId.isEmpty())
            obj.insert(QStringLiteral("runId"), r.runId);
        if (r.roundId > 0)
            obj.insert(QStringLiteral("roundId"), static_cast<qint64>(r.roundId));
        if (!r.recordId.isEmpty())
            obj.insert(QStringLiteral("recordId"), r.recordId);
        if (!r.imagePath.isEmpty())
            obj.insert(QStringLiteral("imagePath"), r.imagePath);
        ts << QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)) << "\n";
    }
    ts.flush();
    if (!finishAppend(f, path, error))
        return false;
    if (writtenPath)
        *writtenPath = path;
    return true;
}

QString alarmFilePath(const QString &dbPath)
{
    return QFileInfo(dbPath).absolutePath() + QStringLiteral("/alarm-spill.jsonl");
}

bool writeAlarms(const QString &dbPath, const QList<AlarmRecord> &alarms,
                 QString *writtenPath, QString *error)
{
    if (error)
        error->clear();
    if (alarms.isEmpty())
        return true;
    const QString path = alarmFilePath(dbPath);
    QMutexLocker<QMutex> lock(&spillMutex());
    if (!prepareAppend(path, error))
        return false;
    QFile f(path);
    if (!openForAppend(f, path, error))
        return false;
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    for (const AlarmRecord &a : alarms) {
        QJsonObject obj;
        const QDateTime stamp = a.timestamp.isValid()
            ? a.timestamp : QDateTime::currentDateTimeUtc();
        obj.insert(QStringLiteral("ts"), stamp.toString(Qt::ISODateWithMs));
        obj.insert(QStringLiteral("module"), a.module);
        obj.insert(QStringLiteral("level"), a.level);
        obj.insert(QStringLiteral("message"), a.message);
        ts << QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)) << "\n";
    }
    ts.flush();
    if (!finishAppend(f, path, error))
        return false;
    if (writtenPath)
        *writtenPath = path;
    return true;
}

QString missingDbPathReason()
{
    return QStringLiteral("数据库路径为空，无法定位兜底目录");
}

QString recordFailureMessage(int count, const QString &detail, const QString &spilledPath)
{
    return QStringLiteral("有 %1 条检测结果未能写入数据库（报表/追溯会缺这一段）：%2。"
                          "已落到 %3（JSONL，可重放入库；现场把该文件发回开发即可）")
        .arg(count).arg(detail).arg(spilledPath);
}

QString recordFailureSpillFailedMessage(int count, const QString &detail,
                                         const QString &spillError)
{
    return QStringLiteral("有 %1 条检测结果未能写入数据库，且落盘兜底也失败：%2。兜底原因：%3")
        .arg(count).arg(detail).arg(spillError);
}

} // namespace InspectionSpill
