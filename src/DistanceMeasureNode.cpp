#include "DistanceMeasureNode.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "Port.h"
#include <cmath>

DistanceMeasureNode::DistanceMeasureNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("两点距离"));
    m_type = MEASUREMENT;
}

void DistanceMeasureNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("测量结果"), PortDataType::Measure);
    registerParams({
        makeDoubleParam(QStringLiteral("p1Row"), 100.0, 0.0, 100000.0, QStringLiteral("点1行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("p1Col"), 100.0, 0.0, 100000.0, QStringLiteral("点1列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("p2Row"), 200.0, 0.0, 100000.0, QStringLiteral("点2行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("p2Col"), 200.0, 0.0, 100000.0, QStringLiteral("点2列"), QStringLiteral("px")),
        // VM4.4「点点测量」官方输出角度范围（本机帮助 GUID-352A1EEE…）：
        // 可选 -90°~90° 或 -180°~180°；角度 = 两点连线与水平线夹角。
        makeEnumParam(QStringLiteral("angleRange"), 0,
                      {QStringLiteral("-90\u00B0~90\u00B0"), QStringLiteral("-180\u00B0~180\u00B0")},
                      QStringLiteral("输出角度范围")),
    });
    setParamTooltip(QStringLiteral("p1Row"),
                    QStringLiteral("第一个点的行坐标（像素）"));
    setParamTooltip(QStringLiteral("p1Col"),
                    QStringLiteral("第一个点的列坐标（像素）"));
    setParamTooltip(QStringLiteral("p2Row"),
                    QStringLiteral("第二个点的行坐标（像素）"));
    setParamTooltip(QStringLiteral("p2Col"),
                    QStringLiteral("第二个点的列坐标（像素）"));
    setParamTooltip(QStringLiteral("angleRange"),
                    QStringLiteral("只影响角度字段：两点连线与水平线夹角，顺时针为正"));
}

void DistanceMeasureNode::run(bool)
{
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("两点距离：输入图像尚未初始化");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }
        auto pv = [this](const QString &n, double d) { return m_params.value(n, d).toDouble(); };
        const double r1 = pv(QStringLiteral("p1Row"), 100);
        const double c1 = pv(QStringLiteral("p1Col"), 100);
        const double r2 = pv(QStringLiteral("p2Row"), 200);
        const double c2 = pv(QStringLiteral("p2Col"), 200);
        // OP-054 补漏：坐标可能来自绕过 setParam 钳制的路径，NaN/Inf 不得进入距离/角度计算。
        if (!std::isfinite(r1) || !std::isfinite(c1) || !std::isfinite(r2) || !std::isfinite(c2)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("两点距离：坐标参数必须是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }
        const double dist = std::hypot(r2 - r1, c2 - c1);
        if (!std::isfinite(dist)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("两点距离：计算结果不是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }
        if (!(dist > 0.0)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("两点距离：两个测量点重合，角度无定义");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }

        // 官方角度：两点连线与水平线的夹角，顺时针为正（图像 y 向下，
        // atan2(dy,dx) 正值即视觉顺时针，与 LineCircleMeasureNode::lineAngle 同口径）。
        // 角度范围 -90~90 / -180~180 由官方「输出角度范围」参数控制。
        double angle = std::atan2(r2 - r1, c2 - c1) * 180.0 / 3.14159265358979323846;
        while (angle <= -180.0) angle += 360.0;
        while (angle > 180.0) angle -= 360.0;
        if (m_params.value(QStringLiteral("angleRange"), 0).toInt() == 0) {
            if (angle > 90.0) angle -= 180.0;
            else if (angle < -90.0) angle += 180.0;
        }
        m_params[QStringLiteral("lineAngle")] = angle;

        MeasureResult res;
        res.type = QStringLiteral("point_point");
        res.valueName = QStringLiteral("距离");
        res.valid = true;
        res.value = dist;
        res.point1 = QPointF(c1, r1);
        res.point2 = QPointF(c2, r2);

        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);

        m_outputImage = m_inputImage;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("两点距离计算异常：%1").arg(QString::fromUtf8(e.what()));
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    }
}

bool DistanceMeasureNode::process()
{
    // 失败/早退轮不得把上一轮角度留在结果表里
    m_params[QStringLiteral("lineAngle")] = 0.0;
    return HalconNode::process();
}

QVector<NodeResultField> DistanceMeasureNode::resultDisplayFields() const
{
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("lineAngle"), QStringLiteral("角度"),
                          QStringLiteral("\u00B0"), 2);
    return fields;
}
