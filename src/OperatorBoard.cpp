#include "OperatorBoard.h"

#include <QtGlobal>

OperatorBoardValues OperatorBoard::compute(const StatisticsReport::Summary &summary,
                                           double avgRoundMs, const QString &flowName)
{
    OperatorBoardValues v;
    v.flowName = flowName;
    v.hasRounds = summary.hasRounds;
    v.totalRounds = summary.totalRounds;
    v.okRounds = summary.okRounds;
    v.ngRounds = summary.ngRounds;
    v.yieldPercent = summary.hasRounds ? summary.yieldPercent : 0.0;
    v.cycleMs = (avgRoundMs > 0.0 && qIsFinite(avgRoundMs)) ? avgRoundMs : 0.0;
    v.uph = v.cycleMs > 0.0 ? int(3600.0 * 1000.0 / v.cycleMs) : 0;
    return v;
}

QString OperatorBoard::totalRoundsText(const OperatorBoardValues &v)
{
    return QString::number(v.totalRounds);
}

QString OperatorBoard::okRoundsText(const OperatorBoardValues &v)
{
    return QString::number(v.okRounds);
}

QString OperatorBoard::ngRoundsText(const OperatorBoardValues &v)
{
    return QString::number(v.ngRounds);
}

QString OperatorBoard::yieldText(const OperatorBoardValues &v)
{
    if (!v.hasRounds)
        return QStringLiteral("--");
    return QStringLiteral("%1%").arg(v.yieldPercent, 0, 'f', 2);
}

QString OperatorBoard::cycleText(const OperatorBoardValues &v)
{
    if (v.cycleMs <= 0.0)
        return QStringLiteral("--");
    return QStringLiteral("%1 ms").arg(v.cycleMs, 0, 'f', 1);
}

QString OperatorBoard::uphText(const OperatorBoardValues &v)
{
    if (v.uph <= 0)
        return QStringLiteral("--");
    return QString::number(v.uph);
}
