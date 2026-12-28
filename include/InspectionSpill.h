#pragma once

#include <QList>
#include <QString>
#include "InspectionRecord.h"

struct AlarmRecord;

/// 写库失败 / 队列满 / 退出超时时的 JSONL 兜底（OP-022 / WS-19）。
///
/// 检测记录与报警各一个文件，均带 64MB 轮转（只留一份 .1 备份）；轮转失败或追加失败
/// 必须返回原因，调用方据此报错，不得谎称已落盘。互斥锁保证多流程/后台线程并发追加
/// 不会交叉写坏同一个兜底文件。
namespace InspectionSpill {

/// 检测记录兜底文件：<库目录>/inspection-spill.jsonl
QString filePath(const QString &dbPath);
bool writeBatch(const QString &dbPath, const QList<InspectionRecord> &batch,
                QString *writtenPath, QString *error);

/// 报警兜底文件：<库目录>/alarm-spill.jsonl
QString alarmFilePath(const QString &dbPath);
bool writeAlarms(const QString &dbPath, const QList<AlarmRecord> &alarms,
                 QString *writtenPath, QString *error);

/// 写库失败/队列满的统一报错文案（轮末与后台写库共用一份，避免两处各写一遍）。
QString missingDbPathReason();
QString recordFailureMessage(int count, const QString &detail, const QString &spilledPath);
QString recordFailureSpillFailedMessage(int count, const QString &detail,
                                         const QString &spillError);

} // namespace InspectionSpill
