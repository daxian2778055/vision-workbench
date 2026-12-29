#include "PointLineDistanceNode.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "Port.h"
#include <cmath>

PointLineDistanceNode::PointLineDistanceNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("点线距离"));
    m_type = MEASUREMENT;
}

void PointLineDistanceNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("测量结果"), PortDataType::Measure);
    registerParams({
        makeDoubleParam(QStringLiteral("pRow"), 100.0, 0.0, 100000.0, QStringLiteral("点行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("pCol"), 100.0, 0.0, 100000.0, QStringLiteral("点列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("lRow1"), 50.0, 0.0, 100000.0, QStringLiteral("线起点行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("lCol1"), 50.0, 0.0, 100000.0, QStringLiteral("线起点列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("lRow2"), 150.0, 0.0, 100000.0, QStringLiteral("线终点行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("lCol2"), 200.0, 0.0, 100000.0, QStringLiteral("线终点列"), QStringLiteral("px")),
    });
    setParamTooltip(QStringLiteral("pRow"),
                    QStringLiteral("被测点的行坐标（像素，向下为正）"));
    setParamTooltip(QStringLiteral("pCol"),
                    QStringLiteral("被测点的列坐标（像素，向右为正）"));
    setParamTooltip(QStringLiteral("lRow1"),
                    QStringLiteral("参考直线起点的行坐标（像素）"));
    setParamTooltip(QStringLiteral("lCol1"),
                    QStringLiteral("参考直线起点的列坐标（像素）"));
    setParamTooltip(QStringLiteral("lRow2"),
                    QStringLiteral("参考直线终点的行坐标（像素）"));
    setParamTooltip(QStringLiteral("lCol2"),
                    QStringLiteral("参考直线终点的列坐标（像素）"));
}

void PointLineDistanceNode::run(bool)
{
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点线距离：输入图像尚未初始化");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }
        auto pv = [this](const QString &n, double d) { return m_params.value(n, d).toDouble(); };
        const double pr = pv(QStringLiteral("pRow"), 100);
        const double pc = pv(QStringLiteral("pCol"), 100);
        const double r1 = pv(QStringLiteral("lRow1"), 50);
        const double c1 = pv(QStringLiteral("lCol1"), 50);
        const double r2 = pv(QStringLiteral("lRow2"), 150);
        const double c2 = pv(QStringLiteral("lCol2"), 200);
        // OP-054 补漏：原始参数可能来自绕过 setParam 钳制的路径，任何 NaN/Inf 都不得进入几何计算。
        if (!std::isfinite(pr) || !std::isfinite(pc) || !std::isfinite(r1)
            || !std::isfinite(c1) || !std::isfinite(r2) || !std::isfinite(c2)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点线距离：坐标参数必须是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }

        const double dx = c2 - c1;
        const double dy = r2 - r1;
        const double len = std::hypot(dx, dy);
        if (!(len >= 1e-12)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点线距离：直线两端点重合，无法确定方向");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }
        const double dist = std::fabs(dx * (pr - r1) - dy * (pc - c1)) / len;
        if (!std::isfinite(dist)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("点线距离：计算结果不是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            return;
        }

        MeasureResult res;
        res.type = QStringLiteral("point_line");
        res.valueName = QStringLiteral("距离");
        res.valid = true;
        res.value = dist;
        res.point1 = QPointF(pc, pr);
        res.point2 = QPointF(c1, r1);

        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);

        m_outputImage = m_inputImage;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("点线距离计算异常：%1").arg(QString::fromUtf8(e.what()));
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
