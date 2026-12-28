#include "ConsecutiveNgMonitor.h"

ConsecutiveNgMonitor::ConsecutiveNgMonitor(const Config &config)
    : m_config(config)
{
}

void ConsecutiveNgMonitor::setConfig(const Config &config)
{
    const bool changed = config.enabled != m_config.enabled
                         || config.threshold != m_config.threshold
                         || config.stopOnAlarm != m_config.stopOnAlarm;
    m_config = config;
    if (changed) {
        m_consecutiveNg = 0;
        m_latched = false;
    }
}

void ConsecutiveNgMonitor::reset()
{
    m_consecutiveNg = 0;
    m_latched = false;
}

QString ConsecutiveNgMonitor::Result::text() const
{
    if (!evaluated)
        return QString();
    if (alarmRaised) {
        QString msg = QStringLiteral("连续 %1 件 NG（阈值 %2 件）").arg(consecutiveNg).arg(threshold);
        if (requestStop)
            msg += QStringLiteral("，已联动停止流程");
        return msg;
    }
    if (alarmCleared)
        return QStringLiteral("连续 NG 已复位：出现 OK（此前连续 %1 件 NG）").arg(clearedAfter);
    if (consecutiveNg > 0)
        return QStringLiteral("连续 NG %1 件（阈值 %2 件，未达阈值）").arg(consecutiveNg).arg(threshold);
    return QStringLiteral("连续 NG 已复位（当前 0 件）");
}

ConsecutiveNgMonitor::Result ConsecutiveNgMonitor::evaluate(bool roundPassed)
{
    Result result;
    if (!m_config.isValid() || !m_config.enabled)
        return result;   // 配置非法或默认关闭：不判定、不报警、不动计数

    result.evaluated = true;
    result.threshold = m_config.threshold;
    result.stopOnAlarm = m_config.stopOnAlarm;

    if (roundPassed) {
        if (m_latched) {
            result.alarmCleared = true;
            result.clearedAfter = m_consecutiveNg;
        }
        m_consecutiveNg = 0;
        m_latched = false;
    } else {
        ++m_consecutiveNg;
        if (!m_latched && m_consecutiveNg >= m_config.threshold) {
            result.alarmRaised = true;
            result.requestStop = m_config.stopOnAlarm;
            m_latched = true;
        }
    }
    result.consecutiveNg = m_consecutiveNg;
    return result;
}
