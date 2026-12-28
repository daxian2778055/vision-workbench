#pragma once

#include <QString>

/// 连续 NG 报警（WS-10）：纯逻辑、可单测、不碰界面与数据库。
///
/// 现场口径：
///  · 逐轮判定：每轮一条最终判定（与统计报表的「整轮汇总」同源，passed 含上报/发送回执）；
///  · 连续 NG 达到阈值 N 件时**触发一次**（闭锁，不重复刷屏）；
///  · 出现一轮 OK 即复位：解除闭锁并给出一次 alarmCleared，之后再连续 N 件才会再报；
///  · 默认关闭（enabled=false），需现场显式开启；
///  · 可选联动停止触发：仅在**新触发**的那一次给出 requestStop=true。
class ConsecutiveNgMonitor
{
public:
    struct Config {
        bool enabled = false;
        int threshold = 3;          ///< 连续 NG 件数阈值（>=1）
        bool stopOnAlarm = false;   ///< 触发时联动停止流程
        bool isValid() const { return !enabled || threshold > 0; }
    };

    struct Result {
        bool evaluated = false;
        int consecutiveNg = 0;      ///< 本次判定后的连续 NG 件数（出现 OK 后为 0）
        int threshold = 0;
        bool stopOnAlarm = false;
        bool alarmRaised = false;   ///< 本次新触发（达到阈值且此前未闭锁）
        bool alarmCleared = false;  ///< 本次复位（出现 OK 且此前处于闭锁）
        int clearedAfter = 0;       ///< 复位前连续 NG 件数（仅 alarmCleared 时有意义）
        bool requestStop = false;   ///< 本次新触发且配置了联动停止
        QString text() const;       ///< 一句话（日志 / 报警历史 / 状态栏共用）
    };

    ConsecutiveNgMonitor() = default;
    explicit ConsecutiveNgMonitor(const Config &config);

    /// 改配置会重置计数与闭锁：否则调大阈值/重新开启后沿用旧计数，表现为"改了不生效"。
    void setConfig(const Config &config);
    Config config() const { return m_config; }
    bool alarmLatched() const { return m_latched; }
    int consecutiveNg() const { return m_consecutiveNg; }
    /// 清计数与闭锁（流程重启 / 手动复位）
    void reset();

    /// 判定一轮：roundPassed=true 表示本轮 OK（复位），false 表示 NG（累加）。
    Result evaluate(bool roundPassed);

private:
    Config m_config;
    int m_consecutiveNg = 0;
    bool m_latched = false;
};
