#include "PointCircleDistanceNode.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "Port.h"
#include <cmath>

PointCircleDistanceNode::PointCircleDistanceNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("点圆距离"));
    m_type = MEASUREMENT;
}

void PointCircleDistanceNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("测量结果"), PortDataType::Measure);
    registerParams({
        makeDoubleParam(QStringLiteral("pRow"), 100.0, 0.0, 100000.0, QStringLiteral("点行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("pCol"), 100.0, 0.0, 100000.0, QStringLiteral("点列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("cRow"), 150.0, 0.0, 100000.0, QStringLiteral("圆心行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("cCol"), 150.0, 0.0, 100000.0, QStringLiteral("圆心列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("radius"), 40.0, 0.0, 100000.0, QStringLiteral("半径"), QStringLiteral("px")),
    });
    setParamTooltip(QStringLiteral("pRow"),
                    QStringLiteral("被测点的行坐标（像素）"));
    setParamTooltip(QStringLiteral("pCol"),
                    QStringLiteral("被测点的列坐标（像素）"));
    setParamTooltip(QStringLiteral("cRow"),
                    QStringLiteral("参考圆圆心的行坐标（像素）"));
    setParamTooltip(QStringLiteral("cCol"),
                    QStringLiteral("参考圆圆心的列坐标（像素）"));
    setParamTooltip(QStringLiteral("radius"),
                    QStringLiteral("参考圆的半径（像素），0 视为退化圆"));
}

void PointCircleDistanceNode::run(bool)
{
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点圆距离：输入图像尚未初始化");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }
        auto pv = [this](const QString &n, double d) { return m_params.value(n, d).toDouble(); };
        const double pr = pv(QStringLiteral("pRow"), 100), pc = pv(QStringLiteral("pCol"), 100);
        const double cr = pv(QStringLiteral("cRow"), 150), cc = pv(QStringLiteral("cCol"), 150);
        const double rad = pv(QStringLiteral("radius"), 40);
        // OP-054 补漏：坐标/半径可能来自绕过 setParam 钳制的路径，先拒绝非有限值再计算。
        if (!std::isfinite(pr) || !std::isfinite(pc) || !std::isfinite(cr)
            || !std::isfinite(cc) || !std::isfinite(rad)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点圆距离：坐标与半径必须是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }
        if (!(rad > 0.0)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点圆距离：圆半径必须大于 0（当前 %1）").arg(rad);
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }

        const double d = std::sqrt((pr - cr) * (pr - cr) + (pc - cc) * (pc - cc));
        const double dist = std::fabs(d - rad);
        if (!std::isfinite(dist)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点圆距离：计算结果不是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }

        MeasureResult res;
        res.type = QStringLiteral("point_circle");
        res.valueName = QStringLiteral("距离");
        res.valid = true;
        res.value = dist;
        res.point1 = QPointF(pc, pr);
        res.point2 = QPointF(cc, cr);

        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);

        m_outputImage = m_inputImage;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("点圆距离计算异常：%1").arg(QString::fromUtf8(e.what()));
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
