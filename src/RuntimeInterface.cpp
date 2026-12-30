#include "RuntimeInterface.h"
#include "AppLog.h"
#include "SessionManager.h"
#include <QSaveFile>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QPair>
#include <QColor>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
/// 让一份撤销/重做快照彻底自持。Qt 隐式共享是**三层**：
/// RuntimeInterface.pages → page.controls → 以及子界面 subPages 里的页与控件。
/// 子界面页会返回裸指针，写回不经过 QList 访问器，所以每页的 controls 也要 detach。
void detachRuntimeSnapshot(RuntimeInterface &snap)
{
    snap.pages.detach();
    for (RuntimeInterfacePage &page : snap.pages)
        page.controls.detach();
    snap.subPages.detach();
    for (auto it = snap.subPages.begin(); it != snap.subPages.end(); ++it)
        it.value().controls.detach();
}
}   // namespace

void RuntimeInterfaceUndoStack::push(const RuntimeInterface &snapshot)
{
    m_undo.append(snapshot);
    detachRuntimeSnapshot(m_undo.last());
    while (m_undo.size() > kMaxDepth)
        m_undo.removeFirst();
    m_redo.clear();
}

bool RuntimeInterfaceUndoStack::undo(RuntimeInterface &current)
{
    if (m_undo.isEmpty())
        return false;
    m_redo.append(current);
    current = m_undo.takeLast();
    return true;
}

bool RuntimeInterfaceUndoStack::redo(RuntimeInterface &current)
{
    if (m_redo.isEmpty())
        return false;
    m_undo.append(current);
    current = m_redo.takeLast();
    return true;
}

void RuntimeInterfaceUndoStack::clear()
{
    m_undo.clear();
    m_redo.clear();
}

QString runtimeControlTypeName(RuntimeControlType type)
{
    switch (type) {
    case RuntimeControlType::ImageView:    return QStringLiteral("图像显示");
    case RuntimeControlType::ValueDisplay: return QStringLiteral("数值显示");
    case RuntimeControlType::TextLabel:    return QStringLiteral("文本标签");
    case RuntimeControlType::StatusLight:  return QStringLiteral("状态灯");
    case RuntimeControlType::Button:       return QStringLiteral("按钮");
    case RuntimeControlType::ResultTable:  return QStringLiteral("结果表格");
    case RuntimeControlType::IoStatus:     return QStringLiteral("IO状态");
    case RuntimeControlType::ParamSetting: return QStringLiteral("参数设置");
    case RuntimeControlType::SwitchControl: return QStringLiteral("开关控制");
    case RuntimeControlType::ComboBox: return QStringLiteral("组合框");
    case RuntimeControlType::TabPage:  return QStringLiteral("Tab页");
    case RuntimeControlType::ImageAsset: return QStringLiteral("图片");
    case RuntimeControlType::WorldClock: return QStringLiteral("世界时钟");
    case RuntimeControlType::LineChart:  return QStringLiteral("线图阵列");
    case RuntimeControlType::MultiLineChart: return QStringLiteral("多数据线图");
    case RuntimeControlType::PieChart:   return QStringLiteral("饼图");
    case RuntimeControlType::SetVariable: return QStringLiteral("设置变量");
    case RuntimeControlType::RunControl:  return QStringLiteral("运行控制");
    case RuntimeControlType::OkNgCount:   return QStringLiteral("OK/NG");
    case RuntimeControlType::ConditionalLight: return QStringLiteral("条件信号灯");
    case RuntimeControlType::MultiImage:  return QStringLiteral("多图像");
    case RuntimeControlType::RunStatus:   return QStringLiteral("运行状态");
    case RuntimeControlType::UiLog:       return QStringLiteral("界面日志");
    case RuntimeControlType::TextEntryCombo: return QStringLiteral("文本框组合");
    case RuntimeControlType::SubInterface: return QStringLiteral("子界面");
    case RuntimeControlType::StatsBoard:   return QStringLiteral("产量看板");
    }
    return QStringLiteral("未知");
}

QString multiImagePanelName(const QList<MultiImagePanel> &panels, int index)
{
    const int i = qMax(0, index);
    const QString name = panels.value(i).name;
    return name.isEmpty() ? QStringLiteral("画面%1").arg(i + 1) : name;
}

namespace {
QString defaultTextEntryFormat(int dataType)
{
    switch (dataType) {
    case 1: return QStringLiteral("%0d");
    case 2: return QStringLiteral("%1.3f");
    default: return QStringLiteral("%s");
    }
}

/// 反向格式化：把 fmt 里的数字进制/宽度/d 模式换成实际数字；没有模式就前缀化。
QString formatIntWithPattern(const QString &fmt, qlonglong v)
{
    static const QRegularExpression re(QStringLiteral("%(\\d*)d"));
    const QRegularExpressionMatch m = re.match(fmt);
    if (!m.hasMatch()) return fmt + QString::number(v);
    QString num = QString::number(v);
    const int width = m.captured(1).toInt();
    if (width > 0 && num.length() < width)
        num = QString(width - num.length(), QLatin1Char('0')) + num;
    QString out = fmt;
    out.replace(m.capturedStart(), m.capturedLength(), num);
    return out;
}

QString formatFloatWithPattern(const QString &fmt, double v)
{
    static const QRegularExpression re(QStringLiteral("%(?:1)?\\.(\\d+)f"));
    const QRegularExpressionMatch m = re.match(fmt);
    if (!m.hasMatch()) return fmt + QString::number(v, 'f', 3);
    const int prec = qBound(0, m.captured(1).toInt(), 12);
    QString out = fmt;
    out.replace(m.capturedStart(), m.capturedLength(),
                QString::number(v, 'f', prec));
    return out;
}
} // namespace

QString formatTextEntry(const TextEntryItem &item, const QVariant &value, bool bound)
{
    if (!bound) return item.text;
    const QString prefix = item.text;
    const QString fmt = item.format.isEmpty()
                            ? defaultTextEntryFormat(item.dataType)
                            : item.format;
    QString body;
    if (item.dataType == 1) {
        bool ok = false;
        const qlonglong n = value.toLongLong(&ok);
        body = ok ? formatIntWithPattern(fmt, n) : fmt + value.toString();
    } else if (item.dataType == 2) {
        bool ok = false;
        const double d = value.toDouble(&ok);
        body = ok ? formatFloatWithPattern(fmt, d) : fmt + value.toString();
    } else {
        const QString s = value.toString();
        const int pos = fmt.indexOf(QStringLiteral("%s"));
        if (pos >= 0) {
            body = fmt;
            body.replace(pos, 2, s);
        } else {
            body = fmt + s;
        }
    }
    return prefix + body;
}

QString textEntryEmptyText()
{
    return QStringLiteral("（未设置字符信息）");
}

QString textEntryDisplayColor(const TextEntryItem &item, const QVariant &value, bool bound)
{
    if (!bound) return item.color;
    const QString s = value.toString();
    bool numOk = false;
    const double v = value.toDouble(&numOk);
    for (const LightCondition &c : item.colorConditions) {
        if (item.dataType == 0) {
            // 官方：string 型仅支持 == / !=
            if (c.op == 4 && s == c.text) return c.color;
            if (c.op == 5 && s != c.text) return c.color;
            continue;
        }
        if (!numOk) continue;
        bool hit = false;
        switch (c.op) {
        case 0: hit = v >= c.threshold; break;
        case 1: hit = v > c.threshold; break;
        case 2: hit = v <= c.threshold; break;
        case 3: hit = v < c.threshold; break;
        case 4: hit = v == c.threshold; break;
        case 5: hit = v != c.threshold; break;
        default: break;
        }
        if (hit) return c.color;
    }
    return item.color;
}

QStringList runtimeExecActionMethods(const QStringList &flowNames)
{
    QStringList methods{QStringLiteral("start"), QStringLiteral("stop"),
                        QStringLiteral("single"), QStringLiteral("trigger")};
    for (const QString &raw : flowNames) {
        const QString flow = raw.trimmed();
        if (flow.isEmpty())
            continue;
        const QString named = QStringLiteral("trigger:") + flow;
        if (!methods.contains(named))
            methods << named;
    }
    return methods;
}

QString runtimeCellText(const QVariant &value)
{
    switch (value.typeId()) {
    case QMetaType::Double:
    case QMetaType::Float:
        return QString::number(value.toDouble(), 'f', 3);
    case QMetaType::Bool:
        return value.toBool() ? QStringLiteral("True") : QStringLiteral("False");
    default:
        return value.toString();
    }
}

namespace {
bool lightConditionMatches(const LightCondition &cond, double value)
{
    switch (cond.op) {
    case 0: return value >= cond.threshold;
    case 1: return value > cond.threshold;
    case 2: return value <= cond.threshold;
    case 3: return value < cond.threshold;
    case 4: return value == cond.threshold;
    case 5: return value != cond.threshold;
    default: return false;
    }
}
}   // namespace

RuntimeLightDecision evaluateConditionalLight(const RuntimeControl &ctrl, const QVariant &value)
{
    RuntimeLightDecision decision;
    decision.color = ctrl.color;
    decision.text = ctrl.displayTitle();
    bool ok = false;
    double v = value.toDouble(&ok);
    if (!ok && value.metaType().id() == QMetaType::Bool) {
        v = value.toBool() ? 1.0 : 0.0;
        ok = true;
    }
    if (!ok)
        return decision;
    for (const LightCondition &cond : ctrl.lightConditions) {
        if (!lightConditionMatches(cond, v)) continue;
        decision.matched = true;
        if (QColor(cond.color).isValid()) decision.color = cond.color;
        if (!cond.text.isEmpty()) decision.text = cond.text;
        break;
    }
    return decision;
}

bool runtimeStatusLightOk(const QVariant &value)
{
    if (value.typeId() == QMetaType::Bool)
        return value.toBool();
    const QString s = value.toString().trimmed().toLower();
    return (s == QStringLiteral("ok") || s == QStringLiteral("true") || s == QStringLiteral("1")
            || s == QStringLiteral("pass"));
}

bool runtimeChartSample(const QVariant &value, double *sample)
{
    const int typeId = value.metaType().id();
    if (typeId != QMetaType::Int && typeId != QMetaType::UInt
        && typeId != QMetaType::LongLong && typeId != QMetaType::ULongLong
        && typeId != QMetaType::Double && typeId != QMetaType::Float
        && typeId != QMetaType::Bool) {
        return false;
    }
    // OP-063：NaN/Inf 不进图表历史——否则量程与 QLineSeries 会被非有限值毒化。
    const double v = (typeId == QMetaType::Bool) ? (value.toBool() ? 1.0 : 0.0)
                                                 : value.toDouble();
    if (!std::isfinite(v))
        return false;
    if (sample)
        *sample = v;
    return true;
}

RuntimeIoStatusDecision evaluateIoStatus(const QVariantMap &ports)
{
    RuntimeIoStatusDecision decision;
    decision.hasSuccess = ports.contains(QStringLiteral("成功"));
    if (decision.hasSuccess)
        decision.successOk = ports.value(QStringLiteral("成功")).toBool();
    decision.text = QStringLiteral("--");
    const QVariant value = ports.value(QStringLiteral("值"));
    if (value.isValid()) {
        decision.text = value.typeId() == QMetaType::Bool
                            ? (value.toBool() ? QStringLiteral("ON") : QStringLiteral("OFF"))
                            : runtimeCellText(value);
    }
    const QString error = ports.value(QStringLiteral("错误")).toString().trimmed();
    if (!error.isEmpty()) {
        decision.text += QStringLiteral("  [%1]").arg(error);
        decision.hasError = true;
    }
    return decision;
}

RuntimeChartRange runtimeChartAxisRange(const QList<ChartSeries> &series,
                                        const QList<QVector<QPointF>> &points,
                                        int historyLimit)
{
    const auto finite = [](double v) { return std::isfinite(v); };
    double lo = 0.0;
    double hi = 0.0;
    bool hasY = false;
    double x0 = 0.0;
    double x1 = 0.0;
    bool hasX = false;
    const int count = qMax(series.size(), points.size());
    for (int i = 0; i < count; ++i) {
        if (i < series.size() && series.at(i).showLimits) {
            const ChartSeries &s = series.at(i);
            if (finite(s.lower) && finite(s.upper)) {
                // 上下限填反按 [min,max] 包络；非有限上下限不计入，避免整段量程变 NaN。
                const double lower = qMin(s.lower, s.upper);
                const double upper = qMax(s.lower, s.upper);
                if (!hasY) { lo = lower; hi = upper; hasY = true; }
                else { lo = qMin(lo, lower); hi = qMax(hi, upper); }
            }
        }
        if (i >= points.size()) continue;
        const QVector<QPointF> &pts = points.at(i);
        for (const QPointF &p : pts) {
            if (!finite(p.x()) || !finite(p.y())) continue;
            if (!hasX) { x0 = p.x(); x1 = p.x(); hasX = true; }
            else { x0 = qMin(x0, p.x()); x1 = qMax(x1, p.x()); }
            if (!hasY) { lo = p.y(); hi = p.y(); hasY = true; }
            else { lo = qMin(lo, p.y()); hi = qMax(hi, p.y()); }
        }
    }
    if (!hasY) { lo = 0.0; hi = 100.0; }
    if (qAbs(hi - lo) < 1e-9) { lo -= 1.0; hi += 1.0; }
    const double pad = (hi - lo) * 0.1;
    RuntimeChartRange range;
    range.yMin = lo - pad;
    range.yMax = hi + pad;
    if (!hasX) {
        range.xMin = 0.0;
        range.xMax = qMax(9, historyLimit - 1);
    } else {
        range.xMin = x0;
        range.xMax = qMax(x0 + 1.0, x1);
    }
    return range;
}

RuntimeChartLimitLines runtimeChartLimitLines(const ChartSeries &series,
                                              const RuntimeChartRange &range)
{
    RuntimeChartLimitLines lines;
    if (!series.showLimits || !std::isfinite(series.lower) || !std::isfinite(series.upper))
        return lines;
    if (!std::isfinite(range.xMin) || !std::isfinite(range.xMax))
        return lines;
    const double lower = qMin(series.lower, series.upper);
    const double upper = qMax(series.lower, series.upper);
    lines.visible = true;
    lines.upper = {QPointF(range.xMin, upper), QPointF(range.xMax, upper)};
    lines.lower = {QPointF(range.xMin, lower), QPointF(range.xMax, lower)};
    return lines;
}

QPointF runtimeChartNextPoint(const QVector<QPointF> &history, double value)
{
    const double x = history.isEmpty() ? 0.0 : history.last().x() + 1.0;
    return QPointF(x, value);
}

void runtimeChartTrimHistory(QVector<QPointF> &history, int historyLimit)
{
    const int limit = qBound(1, historyLimit, 1000);
    while (history.size() > limit)
        history.removeFirst();
}

QString runtimeWorldClockText(const QDateTime &utcNow, int offsetMinutes)
{
    return utcNow.addSecs(static_cast<qint64>(offsetMinutes) * 60)
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString runtimeRunStatusText(bool busy)
{
    return busy ? QStringLiteral("运行中") : QStringLiteral("停止运行");
}

RuntimeMultiImageGrid runtimeMultiImageGrid(int panelCount, int layoutMode)
{
    const int n = qMax(1, panelCount);
    int cols = n;
    if (layoutMode == 1)
        cols = 1;
    else if (layoutMode == 2)
        cols = qMax(1, (n + 1) / 2);
    RuntimeMultiImageGrid grid;
    grid.cols = cols;
    grid.rows = (n + cols - 1) / cols;
    return grid;
}

QVector<QRect> runtimeAlignRects(const QVector<QRect> &rects, RuntimeAlignMode mode)
{
    if (rects.size() < 2)
        return rects;
    const bool spread = (mode == RuntimeAlignMode::HSpread || mode == RuntimeAlignMode::VSpread);
    if (spread && rects.size() < 3)
        return rects;
    QRect bound = rects.first();
    for (const QRect &r : rects)
        bound |= r;
    if (!spread) {
        QVector<QRect> out = rects;
        for (QRect &g : out) {
            switch (mode) {
            case RuntimeAlignMode::Left:    g.moveLeft(bound.left()); break;
            case RuntimeAlignMode::HCenter: g.moveLeft(bound.center().x() - g.width() / 2); break;
            case RuntimeAlignMode::Right:   g.moveRight(bound.right()); break;
            case RuntimeAlignMode::Top:     g.moveTop(bound.top()); break;
            case RuntimeAlignMode::VCenter: g.moveTop(bound.center().y() - g.height() / 2); break;
            case RuntimeAlignMode::Bottom:  g.moveBottom(bound.bottom()); break;
            default: break;
            }
        }
        return out;
    }
    QVector<QPair<int, int>> order;
    order.reserve(rects.size());
    for (int k = 0; k < rects.size(); ++k)
        order.append({ mode == RuntimeAlignMode::HSpread ? rects[k].left() : rects[k].top(), k });
    std::sort(order.begin(), order.end());
    const int n = order.size();
    const int firstKey = order.first().first;
    const int lastKey = order.last().first;
    if (lastKey == firstKey)
        return rects;
    QVector<QRect> out = rects;
    const double step = double(lastKey - firstKey) / (n - 1);
    for (int rank = 1; rank < n - 1; ++rank) {
        const int k = order[rank].second;
        const int want = qRound(firstKey + step * rank);
        if (mode == RuntimeAlignMode::HSpread)
            out[k].moveLeft(want);
        else
            out[k].moveTop(want);
    }
    return out;
}

int runtimeTableRowLimit(int maxRows)
{
    return qBound(1, maxRows, 10000);
}

QStringList runtimeTableRowTexts(int columnCount, const QVariantMap &values)
{
    QStringList texts;
    const int count = qMax(0, columnCount);
    texts.reserve(count);
    for (int c = 0; c < count; ++c)
        texts.append(runtimeCellText(values.value(QString::number(c))));
    return texts;
}

QStringList runtimeTableHeaders(const QList<ResultColumn> &columns)
{
    QStringList headers;
    headers.reserve(columns.size());
    for (const ResultColumn &col : columns)
        headers.append(col.header.isEmpty() ? col.bindKey : col.header);
    return headers;
}

QString runtimeChartTitle(const RuntimeControl &ctrl)
{
    return ctrl.chartTitle.isEmpty() ? ctrl.displayTitle() : ctrl.chartTitle;
}

QString runtimeChartSeriesLabel(const ChartSeries &series)
{
    return series.name.isEmpty() ? series.bindKey : series.name;
}

RuntimeChartHistory::RuntimeChartHistory(int seriesCount)
    : m_points(qMax(0, seriesCount))
{
}

void RuntimeChartHistory::appendSample(int index, double value, int historyLimit)
{
    if (index < 0 || index >= m_points.size())
        return;
    double sample = 0.0;
    if (!runtimeChartSample(QVariant(value), &sample))
        return;
    QVector<QPointF> &pts = m_points[index];
    pts.append(runtimeChartNextPoint(pts, sample));
    runtimeChartTrimHistory(pts, historyLimit);
}

QVector<QPointF> RuntimeChartHistory::points(int index) const
{
    if (index < 0 || index >= m_points.size())
        return {};
    return m_points.at(index);
}

RuntimeChartRange RuntimeChartHistory::axisRange(const QList<ChartSeries> &series,
                                                 int historyLimit) const
{
    return runtimeChartAxisRange(series, m_points, historyLimit);
}

RuntimeChartRange RuntimeChartHistory::seriesAxisRange(int index, const ChartSeries &series,
                                                       int historyLimit) const
{
    return runtimeChartAxisRange(QList<ChartSeries>{series},
                                 QList<QVector<QPointF>>{points(index)}, historyLimit);
}

bool runtimeControlTypeFromName(const QString &name, RuntimeControlType &out)
{
    if (name == QStringLiteral("图像显示")) { out = RuntimeControlType::ImageView; return true; }
    if (name == QStringLiteral("数值显示")) { out = RuntimeControlType::ValueDisplay; return true; }
    if (name == QStringLiteral("文本标签")) { out = RuntimeControlType::TextLabel; return true; }
    if (name == QStringLiteral("状态灯"))   { out = RuntimeControlType::StatusLight; return true; }
    if (name == QStringLiteral("按钮"))     { out = RuntimeControlType::Button; return true; }
    if (name == QStringLiteral("结果表格")) { out = RuntimeControlType::ResultTable; return true; }
    if (name == QStringLiteral("IO状态"))   { out = RuntimeControlType::IoStatus; return true; }
    if (name == QStringLiteral("参数设置")) { out = RuntimeControlType::ParamSetting; return true; }
    if (name == QStringLiteral("开关控制")) { out = RuntimeControlType::SwitchControl; return true; }
    if (name == QStringLiteral("组合框"))   { out = RuntimeControlType::ComboBox; return true; }
    if (name == QStringLiteral("Tab页"))    { out = RuntimeControlType::TabPage; return true; }
    if (name == QStringLiteral("图片"))     { out = RuntimeControlType::ImageAsset; return true; }
    if (name == QStringLiteral("世界时钟")) { out = RuntimeControlType::WorldClock; return true; }
    if (name == QStringLiteral("线图阵列")) { out = RuntimeControlType::LineChart; return true; }
    if (name == QStringLiteral("多数据线图")) { out = RuntimeControlType::MultiLineChart; return true; }
    if (name == QStringLiteral("饼图")) { out = RuntimeControlType::PieChart; return true; }
    if (name == QStringLiteral("设置变量")) { out = RuntimeControlType::SetVariable; return true; }
    if (name == QStringLiteral("运行控制")) { out = RuntimeControlType::RunControl; return true; }
    if (name == QStringLiteral("OK/NG")) { out = RuntimeControlType::OkNgCount; return true; }
    if (name == QStringLiteral("条件信号灯")) { out = RuntimeControlType::ConditionalLight; return true; }
    if (name == QStringLiteral("多图像"))   { out = RuntimeControlType::MultiImage; return true; }
    if (name == QStringLiteral("运行状态")) { out = RuntimeControlType::RunStatus; return true; }
    if (name == QStringLiteral("界面日志")) { out = RuntimeControlType::UiLog; return true; }
    if (name == QStringLiteral("文本框组合")) { out = RuntimeControlType::TextEntryCombo; return true; }
    if (name == QStringLiteral("子界面"))   { out = RuntimeControlType::SubInterface; return true; }
    if (name == QStringLiteral("产量看板")) { out = RuntimeControlType::StatsBoard; return true; }
    return false;
}

namespace {
/// 迭代次数：单次校验约 5~10 ms，人工输入无感，但让离线暴力破解成本高一个量级。
constexpr int kSubPasswordIterations = 20000;

/// 定长比较：长度不同也不提前 return，避免用耗时泄露「前缀匹配了多少字节」。
/// B3 加固（2026-11）：原先用 qMin 只扫短侧，长度差通过"何时退出循环"泄露；
/// 现改成 qMax，超界侧用 0 填充（QByteArray::at 越界返回 '\0'），
/// 长度差本身也被 XOR 进 diff（(a.size() ^ b.size()) 不为 0 时 diff 立刻置位）。
bool constantTimeEquals(const QByteArray &a, const QByteArray &b)
{
    // P3 复核：原先把 a.size()^b.size() 截到 unsigned char（8 位），长度差为 256 的
    // 倍数时该项为 0，摘要后追加 256 个零字节仍会通过校验。用足够宽的 unsigned 累积。
    unsigned diff = static_cast<unsigned>(a.size() ^ b.size());
    const int n = qMax(a.size(), b.size());
    for (int i = 0; i < n; ++i) {
        const unsigned char ca = (i < a.size()) ? static_cast<unsigned char>(a.at(i)) : 0u;
        const unsigned char cb = (i < b.size()) ? static_cast<unsigned char>(b.at(i)) : 0u;
        diff |= ca ^ cb;
    }
    return diff == 0;
}

QByteArray deriveSubPasswordKey(const QString &plain, const QByteArray &salt, int iterations)
{
    QByteArray key = QCryptographicHash::hash(salt + plain.toUtf8(), QCryptographicHash::Sha256);
    for (int i = 0; i < iterations; ++i)
        key = QCryptographicHash::hash(key + salt, QCryptographicHash::Sha256);
    return key;
}
}   // namespace

bool isHashedSubPassword(const QString &stored)
{
    return stored.startsWith(QStringLiteral("pbkdf2$"));
}

QString hashSubPassword(const QString &plain)
{
    if (plain.isEmpty()) return QString();
    // 随机盐：同一密码两次哈希结果不同，避免「两个子界面密码相同」被人一眼看出
    QByteArray salt;
    salt.resize(16);
    for (int i = 0; i < salt.size(); ++i)
        salt[i] = char(QRandomGenerator::global()->bounded(256));
    const QByteArray key = deriveSubPasswordKey(plain, salt, kSubPasswordIterations);
    return QStringLiteral("pbkdf2$%1$%2$%3")
        .arg(kSubPasswordIterations)
        .arg(QString::fromLatin1(salt.toHex()))
        .arg(QString::fromLatin1(key.toHex()));
}

bool verifySubPassword(const QString &plain, const QString &stored)
{
    if (stored.isEmpty()) return true;   // 未设置密码：直接放行
    if (!isHashedSubPassword(stored)) {
        // 兜底：fromJson 已把明文升级为摘要，正常走不到这里；
        // 仍按定长比较，不因长度差异提前返回。
        return constantTimeEquals(plain.toUtf8(), stored.toUtf8());
    }
    const QStringList parts = stored.split(QLatin1Char('$'));
    if (parts.size() != 4) return false;
    bool ok = false;
    const int iterations = parts.at(1).toInt(&ok);
    // 上界防止有人手改布局文件塞个 1e9 让打开子界面卡死
    if (!ok || iterations <= 0 || iterations > 1000000) return false;
    const QByteArray salt = QByteArray::fromHex(parts.at(2).toLatin1());
    const QByteArray want = QByteArray::fromHex(parts.at(3).toLatin1());
    if (salt.isEmpty() || want.isEmpty()) return false;
    const QByteArray got = deriveSubPasswordKey(plain, salt, iterations);
    return constantTimeEquals(got, want);
}

QString runtimeZoneName(RuntimeZone zone)
{
    switch (zone) {
    case RuntimeZone::Canvas:    return QStringLiteral("画布");
    case RuntimeZone::TopBar:    return QStringLiteral("顶部固定栏");
    case RuntimeZone::BottomBar: return QStringLiteral("底部固定栏");
    case RuntimeZone::LeftBar:   return QStringLiteral("左侧固定栏");
    case RuntimeZone::RightBar:  return QStringLiteral("右侧固定栏");
    }
    return QStringLiteral("画布");
}

RuntimeZone zoneAtCanvasPoint(const RuntimeInterfacePage &page, const QSize &canvasSize,
                              const QPoint &pt, QPoint *local)
{
    const int top = qMax(0, page.topBarHeight);
    const int bottom = qMax(0, page.bottomBarHeight);
    const int left = qMax(0, page.leftBarWidth);
    const int right = qMax(0, page.rightBarWidth);
    const int w = qMax(1, canvasSize.width());
    const int h = qMax(1, canvasSize.height());

    // 横条优先：顶部/底部整条覆盖，四个角落也归横条（与视觉一致）
    if (top > 0 && pt.y() < top) {
        if (local) *local = pt;
        return RuntimeZone::TopBar;
    }
    if (bottom > 0 && pt.y() >= h - bottom) {
        if (local) *local = QPoint(pt.x(), pt.y() - (h - bottom));
        return RuntimeZone::BottomBar;
    }
    if (left > 0 && pt.x() < left) {
        if (local) *local = QPoint(pt.x(), pt.y() - top);
        return RuntimeZone::LeftBar;
    }
    if (right > 0 && pt.x() >= w - right) {
        if (local) *local = QPoint(pt.x() - (w - right), pt.y() - top);
        return RuntimeZone::RightBar;
    }
    // 画布区：坐标相对画布区左上角（与 controlGeometry 的 Canvas 分支同口径）
    if (local) *local = QPoint(pt.x() - left, pt.y() - top);
    return RuntimeZone::Canvas;
}

bool scaleCanvasControls(RuntimeInterfacePage &page, const QSize &oldSize, const QSize &newSize)
{
    if (oldSize.width() <= 0 || oldSize.height() <= 0) return false;
    if (newSize.width() <= 0 || newSize.height() <= 0) return false;
    if (oldSize == newSize) return false;

    const double sx = double(newSize.width()) / double(oldSize.width());
    const double sy = double(newSize.height()) / double(oldSize.height());
    for (RuntimeControl &ctrl : page.controls) {
        // 固定栏控件按像素 1:1 绘制，画布尺寸变化不影响它们
        if (ctrl.zone != RuntimeZone::Canvas) continue;
        const QRect g = ctrl.geometry;
        ctrl.geometry = QRect(qRound(g.x() * sx), qRound(g.y() * sy),
                              qMax(40, qRound(g.width() * sx)),
                              qMax(24, qRound(g.height() * sy)));
    }
    return true;
}

bool parseParamActionTarget(const QString &method, const QString &param,
                            QString *nodeName, QString *paramKey, QVariant *value)
{
    const QString node = method.trimmed();
    if (node.isEmpty()) return false;
    const int eq = param.indexOf(QLatin1Char('='));
    if (eq <= 0) return false;          // 没有 '=' 或参数键为空
    const QString key = param.left(eq).trimmed();
    if (key.isEmpty()) return false;
    const QString raw = param.mid(eq + 1).trimmed();

    bool ok = false;
    const double asNum = raw.toDouble(&ok);
    if (nodeName) *nodeName = node;
    if (paramKey) *paramKey = key;
    if (value) *value = ok ? QVariant(asNum) : QVariant(raw);
    return true;
}

// ==================== RuntimeControl JSON ====================

static QJsonObject controlToJson(const RuntimeControl &c)
{
    QJsonObject o;
    o["type"] = runtimeControlTypeName(c.type);
    o["title"] = c.title;
    o["bindType"] = c.bindType;
    o["bindKey"] = c.bindKey;
    o["color"] = c.color;
    o["fontSize"] = c.fontSize;
    // 外观扩展（2026-11-09）：只在非默认时写出，旧布局文件不膨胀
    if (c.bold) o["bold"] = true;
    if (!c.bgColor.isEmpty()) o["bgColor"] = c.bgColor;
    if (!c.borderColor.isEmpty()) o["borderColor"] = c.borderColor;
    if (!c.pressedColor.isEmpty()) o["pressedColor"] = c.pressedColor;
    o["visible"] = c.visible;
    QJsonObject geo;
    geo["x"] = c.geometry.x();
    geo["y"] = c.geometry.y();
    geo["w"] = c.geometry.width();
    geo["h"] = c.geometry.height();
    o["geometry"] = geo;
    // 参数设置 / 开关控制 / 组合框都靠 paramKey 定位节点参数
    if (c.type == RuntimeControlType::ParamSetting
        || c.type == RuntimeControlType::SwitchControl
        || c.type == RuntimeControlType::ComboBox) {
        if (!c.paramKey.isEmpty()) o["paramKey"] = c.paramKey;
    }
    // 所属区域（默认画布，只在非默认时写出）
    if (c.zone != RuntimeZone::Canvas) o["zone"] = int(c.zone);
    if (c.innerTab >= 0) o["innerTab"] = c.innerTab;
    if (c.type == RuntimeControlType::ImageAsset && !c.imagePath.isEmpty())
        o["imagePath"] = c.imagePath;
    if (c.type == RuntimeControlType::WorldClock)
        o["timeZoneOffsetMinutes"] = c.timeZoneOffsetMinutes;
    if (c.type == RuntimeControlType::ComboBox && !c.comboOptions.isEmpty()) {
        QJsonArray opts;
        for (const QString &s : c.comboOptions) opts.append(s);
        o["comboOptions"] = opts;
    }
    if (c.type == RuntimeControlType::ParamSetting) {
        o["paramMin"] = c.paramMin;
        o["paramMax"] = c.paramMax;
    }
    if (c.type == RuntimeControlType::OkNgCount && !c.bindKey2.isEmpty())
        o["bindKey2"] = c.bindKey2;
    if (c.type == RuntimeControlType::ConditionalLight) {
        QJsonArray conds;
        for (const LightCondition &lc : c.lightConditions) {
            QJsonObject co;
            co["op"] = lc.op;
            co["threshold"] = lc.threshold;
            co["color"] = lc.color;
            co["text"] = lc.text;
            conds.append(co);
        }
        o["lightConditions"] = conds;
    }
    if (c.type == RuntimeControlType::MultiImage) {
        QJsonArray panels;
        for (const MultiImagePanel &p : c.imagePanels) {
            QJsonObject po;
            po["name"] = p.name;
            po["bindKey"] = p.bindKey;
            panels.append(po);
        }
        o["imagePanels"] = panels;
        o["multiImageLayout"] = c.multiImageLayout;
    }
    if (c.type == RuntimeControlType::StatsBoard) {
        o["statsFlow"] = c.statsFlow;
        o["statsPeriod"] = c.statsPeriod;
    }
    if (c.type == RuntimeControlType::RunStatus) {
        o["statusSource"] = c.statusSource;
        o["statusFlow"] = c.statusFlow;
        o["idleBgColor"] = c.idleBgColor;
        o["idleFgColor"] = c.idleFgColor;
        o["busyBgColor"] = c.busyBgColor;
        o["busyFgColor"] = c.busyFgColor;
    }
    // 圆角半径由运行状态与子界面共用（官方外观组）。旧实现只在 RunStatus 分支
    // 写出，子界面里设的圆角保存后变回 0（2026-11-10 审核）。
    if (c.type == RuntimeControlType::RunStatus
        || c.type == RuntimeControlType::SubInterface)
        o["cornerRadius"] = c.cornerRadius;
    if (c.type == RuntimeControlType::UiLog) {
        o["logShowTitle"] = c.logShowTitle;
        o["logMaxLines"] = c.logMaxLines;
        o["logHeaderBgColor"] = c.logHeaderBgColor;
        o["logRowBgColor"] = c.logRowBgColor;
        o["logAltRowBgColor"] = c.logAltRowBgColor;
        o["logFontColor"] = c.logFontColor;
    }
    if (c.type == RuntimeControlType::TextEntryCombo) {
        QJsonArray entries;
        for (const TextEntryItem &e : c.textEntries) {
            QJsonObject eo;
            eo["text"] = e.text;
            eo["bindType"] = e.bindType;
            eo["bindKey"] = e.bindKey;
            eo["dataType"] = e.dataType;
            eo["format"] = e.format;
            eo["color"] = e.color;
            QJsonArray conds;
            for (const LightCondition &lc : e.colorConditions) {
                QJsonObject co;
                co["op"] = lc.op;
                co["threshold"] = lc.threshold;
                co["color"] = lc.color;
                co["text"] = lc.text;
                conds.append(co);
            }
            eo["colorConditions"] = conds;
            entries.append(eo);
        }
        o["textEntries"] = entries;
        o["textEntryOrientation"] = c.textEntryOrientation;
        o["textEntrySpacing"] = c.textEntrySpacing;
        o["showTextEntryTitle"] = c.showTextEntryTitle;
        o["textEntryBgColor"] = c.textEntryBgColor;
        o["textEntryBorderColor"] = c.textEntryBorderColor;
        o["textEntryHeaderBgColor"] = c.textEntryHeaderBgColor;
    }
    if (c.type == RuntimeControlType::SubInterface) {
        o["subPageId"] = c.subPageId;
        o["subPassword"] = c.subPassword;
        o["subIconVisible"] = c.subIconVisible;
    }
    // 按钮动作表：只在有内容时写出，旧方案不膨胀
    if (c.type == RuntimeControlType::Button && !c.actions.isEmpty()) {
        QJsonArray acts;
        for (const RuntimeAction &a : c.actions) {
            QJsonObject ao;
            ao["commandType"] = a.commandType;
            ao["method"] = a.method;
            ao["param"] = a.param;
            acts.append(ao);
        }
        o["actions"] = acts;
    }
    if (c.type == RuntimeControlType::ResultTable) {
        QJsonArray cols;
        for (const ResultColumn &col : c.columns) {
            QJsonObject co;
            co["header"] = col.header;
            co["bindType"] = col.bindType;
            co["bindKey"] = col.bindKey;
            cols.append(co);
        }
        o["columns"] = cols;
        o["maxRows"] = c.maxRows;
    }
    if (c.type == RuntimeControlType::LineChart
        || c.type == RuntimeControlType::MultiLineChart
        || c.type == RuntimeControlType::PieChart) {
        QJsonArray seriesArr;
        for (const ChartSeries &s : c.chartSeries) {
            QJsonObject so;
            so["name"] = s.name;
            so["bindType"] = s.bindType;
            so["bindKey"] = s.bindKey;
            so["color"] = s.color;
            so["showLimits"] = s.showLimits;
            so["lower"] = s.lower;
            so["upper"] = s.upper;
            seriesArr.append(so);
        }
        o["chartSeries"] = seriesArr;
        o["chartHistoryLimit"] = c.chartHistoryLimit;
        o["chartTitle"] = c.chartTitle;
        o["showChartTitle"] = c.showChartTitle;
        o["chartBgColor"] = c.chartBgColor;
        o["chartAxisColor"] = c.chartAxisColor;
    }
    return o;
}

static RuntimeControl controlFromJson(const QJsonObject &o, RuntimeControlType type)
{
    RuntimeControl ctrl;
    ctrl.type = type;
    ctrl.title = o["title"].toString();
    ctrl.bindType = o["bindType"].toString();
    ctrl.bindKey = o["bindKey"].toString();
    ctrl.color = o["color"].toString(QStringLiteral("#3a6ea5"));
    ctrl.fontSize = o["fontSize"].toInt(16);
    // 外观扩展：旧布局没有这些键，默认值 = 不绘制/不加粗 ⇒ 外观与旧版一致
    ctrl.bold = o["bold"].toBool(false);
    ctrl.bgColor = o["bgColor"].toString();
    ctrl.borderColor = o["borderColor"].toString();
    ctrl.pressedColor = o["pressedColor"].toString();
    ctrl.visible = o["visible"].toBool(true);

    const QJsonObject geo = o["geometry"].toObject();
    ctrl.geometry = QRect(geo["x"].toInt(20), geo["y"].toInt(20),
                          geo["w"].toInt(240), geo["h"].toInt(160));

    if (ctrl.type == RuntimeControlType::Button) {
        const QJsonArray acts = o["actions"].toArray();
        for (const QJsonValue &av : acts) {
            const QJsonObject ao = av.toObject();
            RuntimeAction a;
            a.commandType = ao["commandType"].toString();
            a.method = ao["method"].toString();
            a.param = ao["param"].toString();
            if (a.commandType.isEmpty()) continue;
            ctrl.actions.append(a);
        }
    }

    if (ctrl.type == RuntimeControlType::ParamSetting
        || ctrl.type == RuntimeControlType::SwitchControl
        || ctrl.type == RuntimeControlType::ComboBox) {
        ctrl.paramKey = o["paramKey"].toString();
    }
    if (ctrl.type == RuntimeControlType::ComboBox) {
        const QJsonArray opts = o["comboOptions"].toArray();
        for (const QJsonValue &v : opts) ctrl.comboOptions << v.toString();
    }
    ctrl.innerTab = qMax(-1, o["innerTab"].toInt(-1));
    const int zoneRaw = o["zone"].toInt(0);
    ctrl.zone = (zoneRaw >= 0 && zoneRaw <= int(RuntimeZone::RightBar))
                    ? RuntimeZone(zoneRaw)
                    : RuntimeZone::Canvas;
    if (ctrl.type == RuntimeControlType::ImageAsset)
        ctrl.imagePath = o["imagePath"].toString();
    if (ctrl.type == RuntimeControlType::WorldClock)
        ctrl.timeZoneOffsetMinutes = o["timeZoneOffsetMinutes"].toInt(480);
    if (ctrl.type == RuntimeControlType::ParamSetting) {
        ctrl.paramMin = o["paramMin"].toDouble(0.0);
        ctrl.paramMax = o["paramMax"].toDouble(100.0);
        if (ctrl.paramMax <= ctrl.paramMin) ctrl.paramMax = ctrl.paramMin + 1.0;
    }
    if (ctrl.type == RuntimeControlType::OkNgCount)
        ctrl.bindKey2 = o["bindKey2"].toString();
    if (ctrl.type == RuntimeControlType::ConditionalLight) {
        const QJsonArray conds = o["lightConditions"].toArray();
        for (const QJsonValue &cv : conds) {
            const QJsonObject co = cv.toObject();
            LightCondition lc;
            lc.op = qBound(0, co["op"].toInt(0), 5);
            lc.threshold = co["threshold"].toDouble(0.0);
            if (!qIsFinite(lc.threshold)) lc.threshold = 0.0;
            lc.color = co["color"].toString(QStringLiteral("#3db97a"));
            lc.text = co["text"].toString();
            ctrl.lightConditions.append(lc);
            if (ctrl.lightConditions.size() >= 64) break;
        }
    }
    if (ctrl.type == RuntimeControlType::MultiImage) {
        const QJsonArray panels = o["imagePanels"].toArray();
        for (int i = 0; i < panels.size() && i < 16; ++i) {
            const QJsonObject po = panels.at(i).toObject();
            MultiImagePanel p;
            p.name = po["name"].toString(QStringLiteral("画面%1").arg(i + 1));
            p.bindKey = po["bindKey"].toString();
            ctrl.imagePanels.append(p);
        }
        ctrl.multiImageLayout = qBound(0, o["multiImageLayout"].toInt(0), 2);
    }
    if (ctrl.type == RuntimeControlType::StatsBoard) {
        ctrl.statsFlow = o["statsFlow"].toString();
        ctrl.statsPeriod = qBound(0, o["statsPeriod"].toInt(0), 3);
    }
    if (ctrl.type == RuntimeControlType::RunStatus) {
        ctrl.statusSource = o["statusSource"].toString(QStringLiteral("all"))
                                    == QLatin1String("flow")
                                ? QStringLiteral("flow") : QStringLiteral("all");
        ctrl.statusFlow = o["statusFlow"].toString();
        ctrl.idleBgColor = o["idleBgColor"].toString(QStringLiteral("#4a4a52"));
        ctrl.idleFgColor = o["idleFgColor"].toString(QStringLiteral("#d0d0d8"));
        ctrl.busyBgColor = o["busyBgColor"].toString(QStringLiteral("#3db97a"));
        ctrl.busyFgColor = o["busyFgColor"].toString(QStringLiteral("#ffffff"));
    }
    if (ctrl.type == RuntimeControlType::RunStatus
        || ctrl.type == RuntimeControlType::SubInterface)
        ctrl.cornerRadius = qBound(0, o["cornerRadius"].toInt(0), 40);
    if (ctrl.type == RuntimeControlType::UiLog) {
        ctrl.logShowTitle = o["logShowTitle"].toBool(true);
        ctrl.logMaxLines = qBound(10, o["logMaxLines"].toInt(500), 5000);
        ctrl.logHeaderBgColor = o["logHeaderBgColor"].toString(QStringLiteral("#20262a"));
        ctrl.logRowBgColor = o["logRowBgColor"].toString(QStringLiteral("#17171c"));
        ctrl.logAltRowBgColor = o["logAltRowBgColor"].toString(QStringLiteral("#1c1c22"));
        ctrl.logFontColor = o["logFontColor"].toString(QStringLiteral("#d8d8e0"));
    }
    if (ctrl.type == RuntimeControlType::TextEntryCombo) {
        const QJsonArray entries = o["textEntries"].toArray();
        for (int i = 0; i < entries.size() && i < 64; ++i) {
            const QJsonObject eo = entries.at(i).toObject();
            TextEntryItem e;
            e.text = eo["text"].toString();
            e.bindType = eo["bindType"].toString();
            e.bindKey = eo["bindKey"].toString();
            e.dataType = qBound(0, eo["dataType"].toInt(0), 2);
            e.format = eo["format"].toString();
            e.color = eo["color"].toString(QStringLiteral("#d8d8e0"));
            const QJsonArray conds = eo["colorConditions"].toArray();
            for (const QJsonValue &cv : conds) {
                if (e.colorConditions.size() >= 32) break;
                const QJsonObject co = cv.toObject();
                LightCondition lc;
                lc.op = qBound(0, co["op"].toInt(0), 5);
                lc.threshold = co["threshold"].toDouble(0.0);
                if (!qIsFinite(lc.threshold)) lc.threshold = 0.0;
                lc.color = co["color"].toString(QStringLiteral("#3db97a"));
                lc.text = co["text"].toString();
                e.colorConditions.append(lc);
            }
            ctrl.textEntries.append(e);
        }
        ctrl.textEntryOrientation = qBound(0, o["textEntryOrientation"].toInt(0), 1);
        ctrl.textEntrySpacing = qBound(0, o["textEntrySpacing"].toInt(4), 40);
        ctrl.showTextEntryTitle = o["showTextEntryTitle"].toBool(true);
        ctrl.textEntryBgColor = o["textEntryBgColor"].toString();
        ctrl.textEntryBorderColor = o["textEntryBorderColor"].toString();
        ctrl.textEntryHeaderBgColor =
            o["textEntryHeaderBgColor"].toString(QStringLiteral("#20262a"));
    }
    if (ctrl.type == RuntimeControlType::SubInterface) {
        ctrl.subPageId = o["subPageId"].toString();
        ctrl.subPassword = o["subPassword"].toString();
    // 明文密码就地升级为摘要（2026-11-11）：格式改成摘要存储后，用户已有布局里的
    // 密码仍然有效，只是此后写回的文件里不再出现明文。
    if (!ctrl.subPassword.isEmpty() && !isHashedSubPassword(ctrl.subPassword))
        ctrl.subPassword = hashSubPassword(ctrl.subPassword);
        ctrl.subIconVisible = o["subIconVisible"].toBool(true);
    }

    if (ctrl.type == RuntimeControlType::ResultTable) {
        const QJsonArray cols = o["columns"].toArray();
        for (const QJsonValue &cv : cols) {
            const QJsonObject co = cv.toObject();
            ResultColumn col;
            col.header = co["header"].toString();
            col.bindType = co["bindType"].toString(QStringLiteral("global"));
            col.bindKey = co["bindKey"].toString();
            ctrl.columns.append(col);
        }
        ctrl.maxRows = runtimeTableRowLimit(o["maxRows"].toInt(100));
    }
    if (ctrl.type == RuntimeControlType::LineChart
        || ctrl.type == RuntimeControlType::MultiLineChart
        || ctrl.type == RuntimeControlType::PieChart) {
        const QJsonArray seriesArr = o["chartSeries"].toArray();
        for (const QJsonValue &sv : seriesArr) {
            const QJsonObject so = sv.toObject();
            ChartSeries s;
            s.bindType = so["bindType"].toString(QStringLiteral("global"));
            s.bindKey = so["bindKey"].toString();
            if (s.bindKey.isEmpty()) continue;
            s.name = so["name"].toString(s.bindKey);
            s.color = so["color"].toString(QStringLiteral("#4FC3F7"));
            s.showLimits = so["showLimits"].toBool(false);
            s.lower = so["lower"].toDouble(0.0);
            s.upper = so["upper"].toDouble(100.0);
            if (s.upper <= s.lower) s.upper = s.lower + 1.0;
            ctrl.chartSeries.append(s);
        }
        ctrl.chartHistoryLimit = qBound(1, o["chartHistoryLimit"].toInt(30), 1000);
        ctrl.chartTitle = o["chartTitle"].toString();
        ctrl.showChartTitle = o["showChartTitle"].toBool(true);
        ctrl.chartBgColor = o["chartBgColor"].toString(QStringLiteral("#1e1e24"));
        ctrl.chartAxisColor = o["chartAxisColor"].toString(QStringLiteral("#9aa0b0"));
    }
    return ctrl;
}

// ==================== RuntimeInterfacePage ====================

RuntimeControl *RuntimeInterfacePage::addControl(RuntimeControlType type, const QRect &geo)
{
    RuntimeControl ctrl;
    ctrl.type = type;
    ctrl.title = ctrl.defaultTitle();
    ctrl.geometry = geo;
    controls.append(ctrl);
    return &controls.last();
}

void RuntimeInterfacePage::removeControl(int index)
{
    if (index >= 0 && index < controls.size())
        controls.removeAt(index);
}

void RuntimeInterfacePage::clear()
{
    controls.clear();
}

int RuntimeInterfacePage::indexOf(const RuntimeControl *ctrl) const
{
    for (int i = 0; i < controls.size(); ++i) {
        if (&controls[i] == ctrl) return i;
    }
    return -1;
}

QJsonObject RuntimeInterfacePage::toJson() const
{
    QJsonObject root;
    root["pageName"] = pageName;
    QJsonArray arr;
    for (const RuntimeControl &c : controls)
        arr.append(controlToJson(c));
    root["controls"] = arr;
    // 固定栏（0 = 无该方向固定栏）+ 各栏分割格数
    QJsonObject bars;
    bars["top"] = topBarHeight;
    bars["bottom"] = bottomBarHeight;
    bars["left"] = leftBarWidth;
    bars["right"] = rightBarWidth;
    bars["topSlots"] = topBarSlots;
    bars["bottomSlots"] = bottomBarSlots;
    bars["leftSlots"] = leftBarSlots;
    bars["rightSlots"] = rightBarSlots;
    root["bars"] = bars;
    // 页内二级 Tab（空 = 未启用）
    if (!innerTabNames.isEmpty()) {
        QJsonArray tabs;
        for (const QString &n : innerTabNames) tabs.append(n);
        QJsonObject t;
        t["names"] = tabs;
        t["height"] = innerTabHeight;
        t["default"] = defaultInnerTab;
        root["innerTabs"] = t;
    }
    return root;
}

bool RuntimeInterfacePage::fromJson(const QJsonObject &json)
{
    if (!json.contains("controls")) return false;
    controls.clear();
    pageName = json["pageName"].toString(QStringLiteral("页面1"));
    const QJsonObject bars = json["bars"].toObject();
    topBarHeight = bars["top"].toInt(0);
    bottomBarHeight = bars["bottom"].toInt(0);
    leftBarWidth = bars["left"].toInt(0);
    rightBarWidth = bars["right"].toInt(0);
    // 分割格数至少 1 格，避免除零与"零格栏"
    topBarSlots = qMax(1, bars["topSlots"].toInt(1));
    bottomBarSlots = qMax(1, bars["bottomSlots"].toInt(1));
    leftBarSlots = qMax(1, bars["leftSlots"].toInt(1));
    rightBarSlots = qMax(1, bars["rightSlots"].toInt(1));

    // 页内二级 Tab：名字列表空即未启用
    innerTabNames.clear();
    const QJsonObject tabs = json["innerTabs"].toObject();
    for (const QJsonValue &v : tabs["names"].toArray()) {
        const QString n = v.toString();
        if (!n.isEmpty()) innerTabNames << n;
    }
    innerTabHeight = qMax(16, tabs["height"].toInt(36));
    defaultInnerTab = qMax(0, tabs["default"].toInt(0));
    if (defaultInnerTab >= innerTabNames.size()) defaultInnerTab = 0;

    const QJsonArray arr = json["controls"].toArray();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        RuntimeControlType type;
        if (!runtimeControlTypeFromName(o["type"].toString(), type))
            continue;
        controls.append(controlFromJson(o, type));
    }
    // 越界的 Tab 归属退回 -1（画布）：删标签/少标签不会留下指向不存在 Tab 的控件。
    // 这是页级方案（无父引用）相对"容器控件"的关键优势——退化行为是可定义的。
    for (RuntimeControl &c : controls) {
        if (c.innerTab >= innerTabNames.size())
            c.innerTab = -1;
    }
    return true;
}

// ==================== RuntimeInterface（多页） ====================

void RuntimeInterface::ensurePage()
{
    if (pages.isEmpty())
        pages.append(RuntimeInterfacePage());
    if (currentPageIndex < 0 || currentPageIndex >= pages.size())
        currentPageIndex = 0;
}

RuntimeInterfacePage *RuntimeInterface::page(int index)
{
    ensurePage();
    if (index < 0 || index >= pages.size()) return nullptr;
    return &pages[index];
}

RuntimeInterfacePage *RuntimeInterface::currentPage()
{
    ensurePage();
    return &pages[currentPageIndex];
}

int RuntimeInterface::addPage()
{
    RuntimeInterfacePage p;
    p.pageName = QStringLiteral("页面%1").arg(pages.size() + 1);
    pages.append(p);
    return pages.size() - 1;
}

void RuntimeInterface::removePage(int index)
{
    if (pages.size() <= 1) return;   // 至少保留一页
    if (index < 0 || index >= pages.size()) return;
    pages.removeAt(index);
    if (currentPageIndex >= pages.size())
        currentPageIndex = pages.size() - 1;
    // 删页后清理不再被引用的子界面（级联）
    const QStringList subIds = subPages.keys();
    for (const QString &sid : subIds)
        removeSubPageIfUnused(sid);
}

int RuntimeInterface::totalControlCount() const
{
    int n = 0;
    for (const RuntimeInterfacePage &p : pages)
        n += p.controls.size();
    return n;
}

QString RuntimeInterface::createSubPage(const QString &pageName)
{
    int n = 1;
    QString id;
    do {
        id = QStringLiteral("sub%1").arg(n++);
    } while (subPages.contains(id));
    RuntimeInterfacePage p;
    p.pageName = pageName.isEmpty()
                     ? QStringLiteral("子界面%1").arg(subPages.size() + 1)
                     : pageName;
    subPages.insert(id, p);
    return id;
}

RuntimeInterfacePage *RuntimeInterface::subPage(const QString &id)
{
    auto it = subPages.find(id);
    return it == subPages.end() ? nullptr : &it.value();
}

int RuntimeInterface::subPageDepth(const QString &id) const
{
    if (!subPages.contains(id)) return -1;
    QSet<QString> seen;
    QList<QPair<QString, int>> queue;   // 子页 id, 深度
    for (const RuntimeInterfacePage &p : pages) {
        for (const RuntimeControl &c : p.controls) {
            if (c.type == RuntimeControlType::SubInterface && subPages.contains(c.subPageId))
                queue.append({c.subPageId, 1});
        }
    }
    for (int head = 0; head < queue.size(); ++head) {
        const QString cur = queue.at(head).first;
        const int depth = queue.at(head).second;
        if (seen.contains(cur)) continue;
        seen.insert(cur);
        if (cur == id) return depth;
        const auto it = subPages.constFind(cur);
        if (it == subPages.constEnd()) continue;
        for (const RuntimeControl &c : it.value().controls) {
            if (c.type == RuntimeControlType::SubInterface && !c.subPageId.isEmpty())
                queue.append({c.subPageId, depth + 1});
        }
    }
    return -1;   // 存在但不可从根页到达（孤儿页）
}

bool RuntimeInterface::subPageReferenced(const QString &id) const
{
    auto referencedBy = [&id](const RuntimeInterfacePage &p) {
        for (const RuntimeControl &c : p.controls) {
            if (c.type == RuntimeControlType::SubInterface && c.subPageId == id)
                return true;
        }
        return false;
    };
    for (const RuntimeInterfacePage &p : pages)
        if (referencedBy(p)) return true;
    for (const RuntimeInterfacePage &p : subPages)
        if (referencedBy(p)) return true;
    return false;
}

bool RuntimeInterface::removeSubPageIfUnused(const QString &id)
{
    if (!subPages.contains(id)) return false;
    if (subPageReferenced(id)) return false;
    QStringList children;
    for (const RuntimeControl &c : subPages.value(id).controls) {
        if (c.type == RuntimeControlType::SubInterface && !c.subPageId.isEmpty())
            children << c.subPageId;
    }
    subPages.remove(id);
    for (const QString &child : children)
        removeSubPageIfUnused(child);   // 级联清理不再被引用的子页
    return true;
}

QJsonObject RuntimeInterface::toJson() const
{
    QJsonObject root;
    QJsonArray pageArr;
    for (const RuntimeInterfacePage &p : pages)
        pageArr.append(p.toJson());
    root["pages"] = pageArr;
    QJsonObject subObj;
    for (auto it = subPages.constBegin(); it != subPages.constEnd(); ++it)
        subObj.insert(it.key(), it.value().toJson());
    root["subPages"] = subObj;
    root["currentPage"] = currentPageIndex;
    // 画布（所有页共用一块画布）
    QJsonObject cv;
    cv["width"] = canvas.width;
    cv["height"] = canvas.height;
    cv["showGrid"] = canvas.showGrid;
    cv["gridColor"] = canvas.gridColor;
    cv["bgColor"] = canvas.bgColor;
    root["canvas"] = cv;
    // 版本契约（2026-11-10）：与方案文件同级，便于诊断与未来演进
    root["schemaVersion"] = kLayoutSchemaVersion;
    return root;
}

bool RuntimeInterface::validateStructure()
{
    // ① 悬空 subPageId：指向不存在的子页。清空即可（运行时不再显示空白子界面），
    //    属可修复问题，记入 warning 让调用方能提示。
    int dangling = 0;
    auto fixPage = [this, &dangling](RuntimeInterfacePage &p) {
        for (RuntimeControl &c : p.controls) {
            if (c.type == RuntimeControlType::SubInterface
                && !c.subPageId.isEmpty() && !subPages.contains(c.subPageId)) {
                c.subPageId.clear();
                ++dangling;
            }
        }
    };
    for (RuntimeInterfacePage &p : pages) fixPage(p);
    for (auto it = subPages.begin(); it != subPages.end(); ++it) fixPage(it.value());
    if (dangling > 0)
        m_loadWarning = QStringLiteral("已清理 %1 处指向不存在子界面的引用").arg(dangling);

    // ② 环 / 超深：显式栈 DFS，路径集合判环、深度上限判超深、展开数上限防爆。
    //    环会让子界面递归展开永不终止，超深会拖垮运行界面，两者都拒收文件。
    struct Node { QString id; int depth; QSet<QString> path; };
    QList<Node> todo;
    const auto collect = [&todo](const RuntimeInterfacePage &p) {
        for (const RuntimeControl &c : p.controls) {
            if (c.type == RuntimeControlType::SubInterface && !c.subPageId.isEmpty()) {
                QSet<QString> path;
                path.insert(c.subPageId);
                todo.append({c.subPageId, 1, path});
            }
        }
    };
    for (const RuntimeInterfacePage &p : pages) collect(p);

    for (int head = 0; head < todo.size(); ++head) {
        if (todo.size() > 4096) {
            m_loadWarning = QStringLiteral("子界面引用图过于复杂，已拒绝加载");
            return false;
        }
        const Node n = todo.at(head);
        if (n.depth > kMaxSubPageDepth) {
            m_loadWarning = QStringLiteral("子界面嵌套超过 %1 层，已拒绝加载")
                                .arg(kMaxSubPageDepth);
            return false;
        }
        const auto it = subPages.constFind(n.id);
        if (it == subPages.constEnd()) continue;
        for (const RuntimeControl &c : it.value().controls) {
            if (c.type != RuntimeControlType::SubInterface || c.subPageId.isEmpty())
                continue;
            if (n.path.contains(c.subPageId)) {
                m_loadWarning = QStringLiteral("子界面引用成环（%1），已拒绝加载")
                                    .arg(c.subPageId);
                return false;
            }
            QSet<QString> path = n.path;
            path.insert(c.subPageId);
            todo.append({c.subPageId, n.depth + 1, path});
        }
    }
    return true;
}

bool RuntimeInterface::fromJson(const QJsonObject &json)
{
    // 版本检查放在**任何状态改动之前**：高版本文件直接拒收且不破坏现有布局。
    // 缺键按 1 处理（防御性解析，不是版本兼容——本仓不做旧项目兼容）。
    const int version = json.value(QStringLiteral("schemaVersion")).toInt(1);
    if (version > kLayoutSchemaVersion) {
        m_loadWarning = QStringLiteral("运行界面布局版本 %1 高于本程序支持的 %2，已拒绝加载")
                            .arg(version).arg(kLayoutSchemaVersion);
        return false;
    }
    m_loadWarning.clear();

    // P6：契约是"任何失败都不改动现有状态"。全部解析到临时对象，成功后再交换；
    // 原实现先 pages.clear() 再校验，失败时把调用对象的布局破坏成空。
    RuntimeInterface parsed;
    // 默认构造自带一页保底；解析前必须清掉，否则加载的页会被追加到保底页后面多出一页
    parsed.pages.clear();
    parsed.subPages.clear();

    // 项目未上线，只保留当前多页格式，不做旧单页格式兼容（2026-11-09 用户口径）
    if (!json.contains("pages") || !json.value(QStringLiteral("pages")).isArray())
        return false;
    const QJsonArray pageArr = json["pages"].toArray();
    for (const QJsonValue &v : pageArr) {
        RuntimeInterfacePage p;
        if (p.fromJson(v.toObject()))
            parsed.pages.append(p);
    }
    parsed.currentPageIndex = json["currentPage"].toInt(0);
    const QJsonObject subObj = json["subPages"].toObject();
    for (auto it = subObj.constBegin(); it != subObj.constEnd(); ++it) {
        RuntimeInterfacePage p;
        if (p.fromJson(it.value().toObject()))
            parsed.subPages.insert(it.key(), p);
    }
    const QJsonObject cv = json["canvas"].toObject();
    parsed.canvas.width = cv["width"].toInt(1200);
    parsed.canvas.height = cv["height"].toInt(760);
    if (parsed.canvas.width < 200) parsed.canvas.width = 200;
    if (parsed.canvas.height < 150) parsed.canvas.height = 150;
    parsed.canvas.showGrid = cv["showGrid"].toBool(false);
    parsed.canvas.gridColor = cv["gridColor"].toString(QStringLiteral("#1e1e1e"));
    parsed.canvas.bgColor = cv["bgColor"].toString(QStringLiteral("#383838"));

    // 结构自检：环/超深是致命错误，绝不能带着这样的引用图进入运行期
    if (!parsed.validateStructure()) {
        m_loadWarning = parsed.m_loadWarning.isEmpty()
                            ? QStringLiteral("运行界面布局结构校验失败（成环或层级过深）")
                            : parsed.m_loadWarning;
        return false;
    }
    parsed.ensurePage();
    if (parsed.pages.isEmpty())
        return false;
    pages.swap(parsed.pages);
    subPages.swap(parsed.subPages);
    std::swap(currentPageIndex, parsed.currentPageIndex);
    canvas = parsed.canvas;
    // 可修复问题（悬空引用清理）的 warning 由 validateStructure 记在 parsed 上，成功后要传递
    m_loadWarning = parsed.m_loadWarning;
    return true;
}

QString RuntimeInterface::saveRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无方案编辑权限，禁止保存运行界面布局");
    return QString();
}

void RuntimeInterface::syncButtonLegacyAction(RuntimeControl &ctrl)
{
    if (!ctrl.actions.isEmpty()
        && ctrl.actions.first().commandType == QLatin1String("exec")) {
        ctrl.bindType = QStringLiteral("action");
        ctrl.bindKey = ctrl.actions.first().method;
        return;
    }
    ctrl.bindType = QStringLiteral("none");
    ctrl.bindKey.clear();
}

bool RuntimeInterface::saveToFile(const QString &fileName) const
{
    // OP-083：运行界面布局是全局配置，保存同样过写闸与角色闸，避免绕过设计器菜单限制。
    if (!saveRefusalReason().isEmpty()) {
        VFP_DEBUG << "运行界面布局保存被写操作闸或角色权限拒绝:" << fileName;
        return false;
    }
    // 原子写（QSaveFile）：运行界面布局是全局单文件，写坏即"界面全空"
    QSaveFile f(fileName);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    // OP-081：写短写/失败不能靠 commit 兜底（错误路径可能留下半份或假成功）。
    const QByteArray payload = QJsonDocument(toJson()).toJson(QJsonDocument::Indented);
    if (f.write(payload) != payload.size()) {
        f.cancelWriting();
        return false;
    }
    return f.commit();
}

bool RuntimeInterface::loadFromFile(const QString &fileName)
{
    QFile f(fileName);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    const QByteArray data = f.readAll();
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    return fromJson(doc.object());
}

QStringList RuntimeInterface::staleBindings(const QSet<QString> &globals,
                                            const QSet<QString> &nodes) const
{
    QStringList bad;
    const auto checkBinding = [&](const QString &bindType, const QString &bindKey) {
        if (bindKey.isEmpty())
            return;
        if (bindType == QLatin1String("global") && !globals.contains(bindKey))
            bad << QStringLiteral("global:%1").arg(bindKey);
        else if (bindType == QLatin1String("node") && !nodes.isEmpty()
                 && !nodes.contains(bindKey))
            bad << QStringLiteral("node:%1").arg(bindKey);
    };
    auto scanPage = [&](const RuntimeInterfacePage &page) {
        for (const RuntimeControl &c : page.controls) {
            // 图像显示必须绑节点；空 bindKey 在预览里只会剩空态棋盘格，不能静默放过。
            if (c.type == RuntimeControlType::ImageView
                && (c.bindKey.isEmpty() || c.bindType.isEmpty())) {
                bad << QStringLiteral("未绑定:%1").arg(c.displayTitle());
            }
            // 多图像：每画面各自绑一个节点图像源
            if (c.type == RuntimeControlType::MultiImage) {
                if (!nodes.isEmpty()) {
                    for (const MultiImagePanel &p : c.imagePanels)
                        if (!p.bindKey.isEmpty() && !nodes.contains(p.bindKey))
                            bad << QStringLiteral("node:%1").arg(p.bindKey);
                }
            }
            // 文本框组合：每行可各自绑全局变量/节点输出
            if (c.type == RuntimeControlType::TextEntryCombo) {
                for (const TextEntryItem &e : c.textEntries)
                    checkBinding(e.bindType, e.bindKey);
            }
            // 结果表格列 / 图表数据源：复合绑定同样参与失效体检（此前只查控件本体，
            // 列/系列绑到已删节点或不存在全局变量时运行视图不报红）。
            for (const ResultColumn &col : c.columns)
                checkBinding(col.bindType, col.bindKey);
            for (const ChartSeries &series : c.chartSeries)
                checkBinding(series.bindType, series.bindKey);
            if (c.bindKey.isEmpty() || c.bindType.isEmpty())
                continue;
            if (c.bindType == QLatin1String("global") && !globals.contains(c.bindKey))
                bad << QStringLiteral("global:%1").arg(c.bindKey);
            // 节点集为空 = "未知"而非"失效"（2026-10-27 P3-6）：启动期先打开运行界面时
            // 项目还没载入，全部 node 绑定会被误判成失效（假红）。
            else if (c.bindType == QLatin1String("node") && !nodes.isEmpty()
                     && !nodes.contains(c.bindKey))
                bad << QStringLiteral("node:%1").arg(c.bindKey);
        }
    };
    for (const RuntimeInterfacePage &page : pages)
        scanPage(page);
    for (const RuntimeInterfacePage &page : subPages)
        scanPage(page);   // 子界面里的绑定同样参与体检
    bad.removeDuplicates();
    return bad;
}
