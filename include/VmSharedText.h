#pragma once

#include <QString>

/// VM 4.4 对齐批次的共享 UI 文案（G-4 重复中文句闸要求：同一句只在一个文件里落字面量）。
/// 这里放的是跨多个算子复用的参数说明与错误提示；新增同类文案请往这里加，
/// 不要在第二个 .cpp 里再抄一遍 QStringLiteral。
namespace VmSharedText
{
/// 本地图像读取的兜底原因（纯读取层与 MVS 图像源节点共用，避免中文重复闸 ADDED）
inline QString imageReadUnknownError()
{
    return QStringLiteral("图像读取未知异常");
}
/// 仿射类算子「填充方式为常量」时 extensionValue 的参数说明
inline QString constantFillGrayHint()
{
    return QStringLiteral("填充方式为常量时使用的灰度值");
}

/// 目录创建失败提示（携带目标路径）
inline QString mkdirFailed(const QString &path)
{
    return QStringLiteral("无法创建目录：%1").arg(path);
}

/// VM「模块结果 → 检测区域」公共字段标签：多个算子在 resultDisplayFields()
/// 里声明同一组字段，字面量只能落在这里一份（G-4 跨文件重复中文句闸）。
inline QString roiCenterXLabel()
{
    return QStringLiteral("检测区域中心点X");
}
inline QString roiCenterYLabel()
{
    return QStringLiteral("检测区域中心点Y");
}

/// 导出类功能共用的错误/状态文案：CalibrationBoard、DiagnosticsCollector、
/// MainWindow 三处都会用，字面量只在这里落一份（G-4 跨文件重复中文句闸）。
/// 格式串：调用方继续 .arg(QDir::toNativeSeparators(...)) 补齐路径
inline QString targetDirMissingFormat()
{
    return QStringLiteral("目标目录不存在：%1");
}
inline QString untitledProjectName()
{
    return QStringLiteral("未命名方案（尚未保存）");
}

/// 报表取数忙态提示：检测报表与统计报表共用，字面量只在这里落一份（G-4 重复中文句闸）。
inline QString reportBusyHint()
{
    return QStringLiteral("正在统计，请稍候…");
}

/// 管理员口令修改成功后的审计/界面文案：口令守卫与主窗共用（G-4 重复中文句闸）。
inline QString adminPasswordUpdated()
{
    return QStringLiteral("管理员口令已更新");
}
}   // namespace VmSharedText
