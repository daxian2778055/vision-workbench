#include "NodeOverlayCollector.h"

#include "NodeBase.h"
#include "HalconNode.h"
#include "DataObject.h"
#include "NodeResultFields.h"
#include "GlobalVariableManager.h"

#include <QRegularExpression>
#include <cmath>

namespace {
/// 参数开关（默认开启）：未注册该键时按默认值走，避免老方案全被关掉
bool showLayer(NodeBase *node, const char *name, bool def = true)
{
    const QVariant v = node->getParam(QString::fromUtf8(name));
    return v.isValid() ? v.toBool() : def;
}

/// 结果文本里的单值格式化：bool 保留 true/false；数值按字段精度（未声明精度用 6 位有效数字）。
QString formatResultValue(const QVariant &value, int decimals)
{
    if (!value.isValid() || value.isNull())
        return QStringLiteral("-");
    if (value.typeId() == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.typeId() == QMetaType::QString)
        return value.toString();
    bool numeric = false;
    const double number = value.toDouble(&numeric);
    if (numeric)
        return decimals >= 0 ? QString::number(number, 'f', decimals)
                             : QString::number(number, 'g', 6);
    return value.toString();
}

/// 结果键取值：执行器本轮快照优先，其次节点参数（结果类算子通常两者都有）。
QVariant resultValueByName(NodeBase *node, const QString &key, const QVariantMap &vars)
{
    auto it = vars.constFind(key);
    if (it != vars.constEnd() && it.value().isValid())
        return it.value();
    return node->getParam(key);
}

/// VM「结果显示 → 文本显示」占位符解析（2026-11-06）。
/// 支持 {module} / {status} / {elapsed} / {global.变量名} / {结果键}；
/// 解析不到的键**保持原样**（{key}），现场能一眼区分"变量名写错"和"值为空"。
QString resolveResultText(NodeBase *node, const QString &content, const QVariantMap &vars)
{
    if (!node || content.isEmpty())
        return content;

    const QVector<NodeResultField> spec = node->resultDisplayFields();
    auto decimalsOf = [&spec](const QString &key) {
        for (const NodeResultField &field : spec) {
            if (field.key == key)
                return field.decimals;
        }
        return -1;
    };

    static const QRegularExpression placeholderRe(QStringLiteral(R"(\{([^{}]+)\})"));
    QString out;
    out.reserve(content.size());
    int lastEnd = 0;
    QRegularExpressionMatchIterator it = placeholderRe.globalMatch(content);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        out += content.mid(lastEnd, match.capturedStart() - lastEnd);
        const QString token = match.captured(1).trimmed();
        bool resolved = true;
        QString replacement;
        if (token == QLatin1String("module")) {
            replacement = node->name();
        } else if (token == QLatin1String("status")) {
            const QVariant ms = node->getParam(QStringLiteral("moduleStatus"));
            replacement = (ms.isValid() && ms.toBool()) ? QStringLiteral("OK")
                                                        : QStringLiteral("NG");
        } else if (token == QLatin1String("elapsed")) {
            replacement = formatResultValue(
                resultValueByName(node, QStringLiteral("elapsedMs"), vars), 0);
        } else if (token.startsWith(QLatin1String("global."))) {
            const QString variableName = token.mid(7).trimmed();
            GlobalVariableManager *gvm = GlobalVariableManager::instance();
            if (gvm && gvm->variableExists(variableName))
                replacement = formatResultValue(gvm->getVariable(variableName), -1);
            else
                resolved = false;
        } else {
            const QVariant value = resultValueByName(node, token, vars);
            if (value.isValid() && !value.isNull())
                replacement = formatResultValue(value, decimalsOf(token));
            else
                resolved = false;
        }
        out += resolved ? replacement : match.captured(0);
        lastEnd = match.capturedEnd();
    }
    out += content.mid(lastEnd);
    return out;
}
}   // namespace

QVector<OverlayShape> collectNodeOverlay(NodeBase *node, const QVariantMap &vars)
{
    QVector<OverlayShape> overlay;
    if (!node) return overlay;

    // ── VM「结果显示 → 图像显示」（2026-11-06）：勾选/颜色/透明度/线宽真正作用到结果图元 ──
    // 未注册这些键的老工程保持原语义（命中绿/未命中灰/判 NG 红），不会被默认值改写。
    const QVariant showImageParam = node->getParam(QStringLiteral("resShowImage"));
    const bool drawResultGraphics = !showImageParam.isValid() || showImageParam.toBool();
    QColor configuredColor;
    const QVariant colorParam = node->getParam(QStringLiteral("resImageColor"));
    if (colorParam.isValid()) {
        const QColor color(colorParam.toString());
        if (color.isValid())
            configuredColor = color;
    }
    const QVariant opacityParam = node->getParam(QStringLiteral("resImageOpacity"));
    const int resultOpacity =
        opacityParam.isValid() ? qBound(0, opacityParam.toInt(), 100) : 100;
    const QVariant lineWidthParam = node->getParam(QStringLiteral("resImageLineWidth"));
    const int resultLineWidth =
        lineWidthParam.isValid() ? qBound(1, lineWidthParam.toInt(), 10) : 2;

    // VM：模块判 NG 但结果有效时，结果叠加层显示为红色（而不是命中绿）。
    // 只有「判 NG 且保留结果」的节点才染色；异常/执行失败没有结果可画。
    // 红色是语义色，不随「叠加颜色」配置改变；配置色只作用于 OK 结果。
    // 一次原子读整轮状态：分别读 moduleStatus（参数表）与 isResultNg() 会在
    // 「轮首刚复位 NG、参数表还是上一轮值」的窗口里拿到矛盾态，导致染色错一轮。
    const NodeBase::ResultState st = node->resultState();
    const bool ng = st.executed && !st.moduleOk && st.resultNg;
    const QColor resultColor =
        ng ? QColor(255, 60, 60) : (configuredColor.isValid() ? configuredColor : QColor(0, 255, 0));

    // B1 统一输出：结果不再挂在端口 1..N，而是与图像同一个对象（附加结果表）。
    // 仍然兼容尚未聚合的节点（例如条件判断的分支端口 / 老插件）：端口 1..N 也扫一遍。
    QVector<MeasureResult> results;
    ConstDataObjectPtr mainData = node->getOutputData(0);
    if (mainData)
        results = mainData->measureResults();
    // 聚合端口已把子输出里的结果全部并入主对象 ⇒ 再扫端口 1..N 只会把同一批结果画两遍。
    // 只有主对象没带结果时（分支类节点 / 尚未聚合的旧插件）才回退按端口扫。
    if (results.isEmpty()) {
        for (int p = 1; p < node->logicalOutputPortCount(); ++p) {
            auto data = node->getOutputData(p);
            if (!data) continue;
            for (const MeasureResult &mr : data->measureResults())
                results.append(mr);
        }
    }
    // 「显示结果图像」未勾选：不画结果图元（ROI/检测区域等编辑参照仍保留，
    // 它们属于搭建期的几何回显，不是模块结果）
    if (!drawResultGraphics)
        results.clear();

    for (const MeasureResult &mr : results) {
        // 未命中也画**灰框候选**（r19 批 A 第 3 步）：VM 的「总能找到，给出分数」——
        // 原先把 !mr.valid 整条丢掉，现场只剩红节点、没有框，无从判断差多少。
        const bool hit = mr.valid;

        OverlayShape s;
        // 命中绿框；未命中灰框候选（r19 批 A 第 3 步）
        s.color = hit ? resultColor : QColor(170, 170, 170);
        if (mr.type == QLatin1String("line")) {
            s.type = OverlayShape::Type::Line;
            s.p1 = mr.point1;
            s.p2 = mr.point2;
        } else if (mr.type == QLatin1String("circle")) {
            s.type = OverlayShape::Type::Circle;
            s.p1 = mr.point1;
            s.radius = mr.value;
            s.text = QStringLiteral("r=%1").arg(mr.value, 0, 'f', 2);
        } else if (mr.type == QLatin1String("template") || mr.type == QLatin1String("feature")) {
            if (mr.extraValues.size() >= 7 && mr.extraValues[5] > 1 && mr.extraValues[6] > 1) {
                s.type = OverlayShape::Type::RotatedRect;
                s.p1 = QPointF(mr.extraValues[1], mr.extraValues[0]);
                s.angleDeg = mr.extraValues[3];
                s.width = mr.extraValues[5];
                s.height = mr.extraValues[6];
                s.text = QStringLiteral("score=%1 a=%2°")
                             .arg(mr.value, 0, 'f', 2)
                             .arg(mr.extraValues[3], 0, 'f', 1);
            } else {
                s.type = OverlayShape::Type::Point;
                s.p1 = mr.point1;
                s.text = QStringLiteral("score=%1").arg(mr.value, 0, 'f', 2);
            }
            // 多目标（r19）：matchList 里除第一实例外，其余也画出来。
            // 尺寸按每目标自己的宽/高列表取（XY 尺度模式下两轴独立，P0-5）；
            // 老工程没有这两个列表时退回「按尺度比例缩放第一实例」的旧口径。
            const QString listText = node->getParam(QStringLiteral("matchList")).toString();
            const QStringList boxWidths = node->getParam(QStringLiteral("matchBoxWidths"))
                                              .toString()
                                              .split(QLatin1Char(','), Qt::SkipEmptyParts);
            const QStringList boxHeights = node->getParam(QStringLiteral("matchBoxHeights"))
                                               .toString()
                                               .split(QLatin1Char(','), Qt::SkipEmptyParts);
            if (!listText.isEmpty()) {
                const QStringList items = listText.split(QLatin1Char(';'), Qt::SkipEmptyParts);
                for (int k = 1; k < items.size(); ++k) {
                    const QStringList f = items[k].split(QLatin1Char(','));
                    if (f.size() < 3)
                        continue;
                    OverlayShape extra;
                    extra.type = OverlayShape::Type::RotatedRect;
                    extra.p1 = QPointF(f[1].toDouble(), f[0].toDouble());
                    // 4..7 项是后加的（角度/尺度/匹配点）；老文件只有 3 项时沿用第一实例的尺寸
                    const double instAngle = f.size() >= 7 ? f[3].toDouble() : s.angleDeg;
                    const double instScale = f.size() >= 7 ? f[4].toDouble() : 0.0;
                    const double baseScale = mr.extraValues.size() >= 5 ? mr.extraValues[4] : 0.0;
                    const double ratio = (instScale > 0.0 && baseScale > 0.0) ? instScale / baseScale : 1.0;
                    const double w = k < boxWidths.size() ? boxWidths.at(k).toDouble() : 0.0;
                    const double h = k < boxHeights.size() ? boxHeights.at(k).toDouble() : 0.0;
                    extra.width = w > 0.0 ? w : s.width * ratio;
                    extra.height = h > 0.0 ? h : s.height * ratio;
                    extra.angleDeg = instAngle;
                    extra.color = s.color;
                    extra.text = QStringLiteral("%1").arg(f[2].toDouble(), 0, 'f', 2);
                    overlay.append(extra);
                    if (f.size() >= 7) {
                        OverlayShape anchor;
                        anchor.type = OverlayShape::Type::Point;
                        anchor.p1 = QPointF(f[6].toDouble(), f[5].toDouble());
                        anchor.color = s.color;
                        overlay.append(anchor);
                    }
                }
            }
            // 匹配点（模板左上角在场景中的位置）：VM 结果表里的“匹配点 X/Y”，画布上也标出来
            if (mr.extraValues.size() >= 11 && showLayer(node, "showMatchPoint")) {
                OverlayShape anchor;
                anchor.type = OverlayShape::Type::Point;
                anchor.p1 = QPointF(mr.extraValues[8], mr.extraValues[7]);
                anchor.color = s.color;
                overlay.append(anchor);
            }
        } else if (mr.type == QLatin1String("contour")) {
            // VM「是否获取轮廓」：模板轮廓特征点在每个命中位姿下的落点。
            // 结果对象里是 [x,y,x,y,...]；「显示特征点」层关闭时只保留匹配框。
            if (!showLayer(node, "showFeaturePoints"))
                continue;
            s.type = OverlayShape::Type::Points;
            for (int i = 0; i + 1 < mr.extraValues.size(); i += 2)
                s.points.append(QPointF(mr.extraValues[i], mr.extraValues[i + 1]));
            if (s.points.isEmpty())
                continue;
        } else if (mr.type == QLatin1String("defect")) {
            for (int i = 0; i + 3 < mr.extraValues.size(); i += 4) {
                OverlayShape box;
                box.type = OverlayShape::Type::RotatedRect;
                box.width = mr.extraValues[i + 2];
                box.height = mr.extraValues[i + 3];
                box.p1 = QPointF(mr.extraValues[i] + box.width * 0.5,
                                 mr.extraValues[i + 1] + box.height * 0.5);
                box.angleDeg = 0;
                box.color = QColor(255, 60, 60);
                overlay.append(box);
            }
            s.type = OverlayShape::Type::Text;
            s.p1 = mr.point1;
            s.text = QStringLiteral("缺陷面积=%1").arg(mr.value, 0, 'f', 0);
            s.color = QColor(255, 60, 60);
        } else if (mr.type == QLatin1String("caliper")) {
            // VM「结果显示 → 图像显示」：边缘点可单独显隐
            if (!showLayer(node, "showCaliperEdge"))
                continue;
            s.type = OverlayShape::Type::Points;
            for (int i = 0; i + 1 < mr.extraValues.size(); i += 2) {
                s.points.append(QPointF(mr.extraValues[i], mr.extraValues[i + 1]));
            }
        } else if (mr.type == QLatin1String("caliperPair")) {
            // 卡尺边对：extraValues=[col1,row1,col2,row2,width,...]。
            // VM 每个边对都标出自己的宽度（旧实现只在最后一个边对上写一次，
            // 多边对时其余边对的宽度无处可读）。
            if (!showLayer(node, "showCaliperPair"))
                continue;
            for (int i = 0; i + 4 < mr.extraValues.size(); i += 5) {
                OverlayShape link;
                link.type = OverlayShape::Type::Line;
                link.p1 = QPointF(mr.extraValues[i], mr.extraValues[i + 1]);
                link.p2 = QPointF(mr.extraValues[i + 2], mr.extraValues[i + 3]);
                link.color = resultColor;
                overlay.append(link);

                // 序号与「当前结果」的「边对0/边对1…」分组一一对应（0 起）
                OverlayShape widthText;
                widthText.type = OverlayShape::Type::Text;
                widthText.p1 = QPointF((link.p1.x() + link.p2.x()) * 0.5,
                                       (link.p1.y() + link.p2.y()) * 0.5);
                widthText.text = QStringLiteral("边对%1 宽=%2")
                                     .arg(i / 5)
                                     .arg(mr.extraValues[i + 4], 0, 'f', 2);
                widthText.color = resultColor;
                overlay.append(widthText);
            }
            continue;
        } else if (mr.type == QLatin1String("rect")) {
            // Blob 检测框：extraValues=[x,y,w,h]（图像坐标左上角 + 宽高），point1=质心
            if (!showLayer(node, "showBlobBox"))
                continue;
            if (mr.extraValues.size() >= 4 && mr.extraValues[2] > 0 && mr.extraValues[3] > 0) {
                s.type = OverlayShape::Type::RotatedRect;
                s.p1 = QPointF(mr.extraValues[0] + mr.extraValues[2] * 0.5,
                               mr.extraValues[1] + mr.extraValues[3] * 0.5);
                s.width = mr.extraValues[2];
                s.height = mr.extraValues[3];
                s.angleDeg = 0.0;
            } else {
                s.type = OverlayShape::Type::Point;
                s.p1 = mr.point1;
            }
        } else if (mr.type == QLatin1String("angle")) {
            // 角度测量：extraValues=[c1a,r1a,c1b,r1b,c2a,r2a,c2b,r2b,(col,row)交点]
            if (!showLayer(node, "showAngleLines"))
                continue;
            if (mr.extraValues.size() >= 8) {
                OverlayShape l1;
                l1.type = OverlayShape::Type::Line;
                l1.p1 = QPointF(mr.extraValues[0], mr.extraValues[1]);
                l1.p2 = QPointF(mr.extraValues[2], mr.extraValues[3]);
                l1.color = resultColor;
                overlay.append(l1);
                OverlayShape l2;
                l2.type = OverlayShape::Type::Line;
                l2.p1 = QPointF(mr.extraValues[4], mr.extraValues[5]);
                l2.p2 = QPointF(mr.extraValues[6], mr.extraValues[7]);
                l2.color = QColor(0, 200, 255);
                overlay.append(l2);
                if (mr.extraValues.size() >= 10) {
                    OverlayShape ix;
                    ix.type = OverlayShape::Type::Point;
                    ix.p1 = QPointF(mr.extraValues[8], mr.extraValues[9]);
                    ix.color = QColor(255, 220, 0);
                    overlay.append(ix);
                }
            }
            s.type = OverlayShape::Type::Text;
            s.p1 = QPointF((mr.extraValues.size() >= 8
                                ? (mr.extraValues[0] + mr.extraValues[2]) * 0.5
                                : mr.point1.x()),
                           (mr.extraValues.size() >= 8
                                ? (mr.extraValues[1] + mr.extraValues[3]) * 0.5
                                : mr.point1.y()));
            s.text = QStringLiteral("夹角=%1°").arg(mr.value, 0, 'f', 2);
        } else {
            s.type = OverlayShape::Type::Point;
            s.p1 = mr.point1;
            s.text = QStringLiteral("%1=%2").arg(mr.valueName).arg(mr.value, 0, 'f', 3);
        }
        overlay.append(s);
    }

    // 结果图元统一套用「图像显示」的线宽/透明度；颜色按上面 resultColor 逐图元定
    // （语义色——未命中灰、角度副线青、交点黄、缺陷红——不被配置色覆盖）
    const int resultShapeCount = int(overlay.size());
    for (int i = 0; i < resultShapeCount; ++i) {
        overlay[i].lineWidth = resultLineWidth;
        overlay[i].opacity = resultOpacity;
    }

    // ── VM「结果显示 → 文本显示」（2026-11-06）──
    // 只有显式配置过（保存了 resShowText 或 resTextContent）才叠加：
    // 老工程没有这些键，不能平白多出一行文字。
    const QVariant showTextParam = node->getParam(QStringLiteral("resShowText"));
    const QVariant contentParam = node->getParam(QStringLiteral("resTextContent"));
    const bool textConfigured = showTextParam.isValid() || contentParam.isValid();
    if (drawResultGraphics && textConfigured
        && (!showTextParam.isValid() || showTextParam.toBool())) {
        const QString content = contentParam.isValid()
                                    ? contentParam.toString()
                                    : QStringLiteral("{module}: {status}  {elapsed}ms");
        const QString resolved = resolveResultText(node, content, vars);
        if (!resolved.trimmed().isEmpty()) {
            OverlayShape text;
            text.type = OverlayShape::Type::Text;
            text.text = resolved;
            // VM「文本显示 → 位置X/位置Y」：文字左上角在图像中的坐标（负值/缺省 = 用四角预设）
            const QVariant posX = node->getParam(QStringLiteral("resTextPosX"));
            const QVariant posY = node->getParam(QStringLiteral("resTextPosY"));
            const bool xyPosition = posX.isValid() && posY.isValid()
                                    && posX.toDouble() >= 0.0 && posY.toDouble() >= 0.0;
            if (xyPosition) {
                text.p1 = QPointF(posX.toDouble(), posY.toDouble());
                text.textPosition = -1;   // -1 = 按 p1 锚点画（图像坐标）
            } else {
                const QVariant pos = node->getParam(QStringLiteral("resTextPosition"));
                text.textPosition = qBound(0, pos.isValid() ? pos.toInt() : 0, 3);
            }
            // VM「文本显示 → OK颜色/NG颜色」：按模块状态取色；老工程只有 resTextColor 时回退单色
            const bool okState =
                resultValueByName(node, QStringLiteral("moduleStatus"), vars).toBool();
            auto colorOf = [](const QVariant &v) {
                if (!v.isValid())
                    return QColor();
                const QColor c(v.toString());
                return c.isValid() ? c : QColor();
            };
            QColor textColor = okState ? colorOf(node->getParam(QStringLiteral("resTextColorOk")))
                                       : colorOf(node->getParam(QStringLiteral("resTextColorNg")));
            if (!textColor.isValid())
                textColor = colorOf(node->getParam(QStringLiteral("resTextColor")));
            text.color = textColor.isValid() ? textColor : QColor(255, 255, 255);   // VM 默认白字
            const QVariant size = node->getParam(QStringLiteral("resTextFontSize"));
            text.fontSize = size.isValid() ? qBound(8, size.toInt(), 48) : 14;
            const QVariant alpha = node->getParam(QStringLiteral("resTextOpacity"));
            text.opacity = alpha.isValid() ? qBound(0, alpha.toInt(), 100) : 100;
            overlay.append(text);
        }
    }

    // VM「结果显示 → 图像显示」各层可单独显隐（截图 4 的眼睛开关）

    // 模板框（只读绿框）：画布上编辑检测区域时，模板在哪必须仍然看得见。
    // 只给"同时有检测区域"的工具画，避免与别的算子的几何 ROI 重复叠一层。
    if (HalconNode *hn = qobject_cast<HalconNode *>(node)) {
        const bool showRegion = showLayer(hn, "showSearchRegion");
        if (showRegion && hn->hasParam(QStringLiteral("searchRegionWidth"))
            && hn->geometryRoiType() != RoiType::None) {
            const RoiShape g = hn->geometryRoi();
            OverlayShape box;
            box.color = QColor(0, 220, 120);
            if (g.type == RoiType::RotatedRect && g.width > 1.0 && g.height > 1.0) {
                box.type = OverlayShape::Type::RotatedRect;
                box.p1 = g.p1;
                box.width = g.width;
                box.height = g.height;
                box.angleDeg = g.angleDeg;
                overlay.append(box);
            } else if (g.type == RoiType::Rect) {
                const QRectF r = QRectF(g.p1, g.p2).normalized();
                if (r.width() > 1.0 && r.height() > 1.0) {
                    box.type = OverlayShape::Type::RotatedRect;
                    box.p1 = r.center();
                    box.width = r.width();
                    box.height = r.height();
                    box.angleDeg = 0.0;
                    overlay.append(box);
                }
            }
        }
    }

    // 检测区域（搜索区域）：模板匹配类工具必须能一眼看到自己的搜索范围。
    // VM 把这块放在图像区配置；我们同样画在主画布上（青框），可拖与否由编辑对象开关决定。
    if (HalconNode *hn = qobject_cast<HalconNode *>(node)) {
        if (showLayer(hn, "showSearchRegion")
            && hn->hasParam(QStringLiteral("searchRegionWidth"))
            && hn->hasParam(QStringLiteral("searchRegionHeight"))) {
            const QString poly =
                hn->getParam(QStringLiteral("searchRegionPolygon")).toString().trimmed();
            if (!poly.isEmpty()) {
                QVector<QPointF> pts;
                for (const QString &it : poly.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
                    const QStringList xy = it.split(QLatin1Char(','));
                    if (xy.size() == 2)
                        pts.append(QPointF(xy[0].toDouble(), xy[1].toDouble()));
                }
                for (int i = 0; i + 1 < pts.size(); ++i) {
                    OverlayShape e;
                    e.type = OverlayShape::Type::Line;
                    e.p1 = pts[i];
                    e.p2 = pts[i + 1];
                    e.color = QColor(0, 200, 255);
                    overlay.append(e);
                }
                if (pts.size() >= 3) {
                    OverlayShape e;
                    e.type = OverlayShape::Type::Line;
                    e.p1 = pts.last();
                    e.p2 = pts.first();
                    e.color = QColor(0, 200, 255);
                    overlay.append(e);
                }
            } else {
                const double col = hn->getParam(QStringLiteral("searchRegionCol")).toDouble();
                const double row = hn->getParam(QStringLiteral("searchRegionRow")).toDouble();
                const double w = hn->getParam(QStringLiteral("searchRegionWidth")).toDouble();
                const double h = hn->getParam(QStringLiteral("searchRegionHeight")).toDouble();
                if (w > 1.0 && h > 1.0) {
                    OverlayShape box;
                    box.type = OverlayShape::Type::RotatedRect;
                    box.p1 = QPointF(col + w * 0.5, row + h * 0.5);
                    box.width = w;
                    box.height = h;
                    box.angleDeg = 0.0;
                    box.color = QColor(0, 200, 255);
                    overlay.append(box);
                }
            }
        }
    }
    return overlay;
}
