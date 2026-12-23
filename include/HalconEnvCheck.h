#pragma once

#include <QString>

/// HALCON 图像层自检结果（不探测区域/测量，那些链路本软件不使用）
enum class HalconEnvStatus {
    Ok,              /// 图像层可用（读图/显示）
    RegionBroken,    /// 保留枚举，当前自检不再返回
    Fatal,           /// 图像层基础调用失败（DLL 缺失/损坏等）
};

/// 帮助菜单：只检查 DeepOCR 可选插件文件是否部署（不加载 HALCON 运行库）。
/// 非 OCR 路径不触碰 HALCON；插件运行时错误由 DeepOCR 节点执行时显式报告。
HalconEnvStatus halconEnvironmentCheck(QString *detail = nullptr);

/// 与 halconEnvironmentCheck 相同（单遍），供内部诊断；节点执行不再据此拦截。
HalconEnvStatus halconRuntimeProbe(QString *detail = nullptr);
