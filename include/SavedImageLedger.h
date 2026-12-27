#pragma once

#include <QDate>
#include <QString>

#include <functional>

/// 存图登记与清理（对标 VM 4.4「输出图像」的存储方式 / 最大保存天数）。
///
/// 每张由本软件写出的图片都登记在保存目录下的 .vfp_saved/yyyyMMdd.lst（一天一个文件）。
/// 清理**只删登记过、且写出后没有被改动过的文件**，绝不按通配符删目录：
/// 用户自己放进来的图、被另存覆盖过的图、经目录联接指到保存目录之外的图都不会被删。
/// 函数可在任意线程调用；长时间清理按批放锁，不长时间挡住正在存图的流程。
namespace SavedImageLedger {

/// 登记一张刚写好的图片；filePath 必须在 root 之内。失败返回 false（图片仍在，只是不会被自动清理）。
bool record(const QString &root, const QString &filePath, const QDate &day = QDate::currentDate());

/// 删除登记日期早于 today - maxDays 的图片，返回删除张数；maxDays <= 0 不清理。
int purgeOlderThan(const QString &root, int maxDays, const QDate &today = QDate::currentDate());

/// 从最旧的开始删，直到 enough() 为真或删满 maxFiles 张；返回删除张数。
int reclaim(const QString &root, const std::function<bool()> &enough, int maxFiles);

/// 后台按天数清理；同一目录、同一天数设置每小时最多跑一次。
void schedulePurge(const QString &root, int maxDays);

} // namespace SavedImageLedger