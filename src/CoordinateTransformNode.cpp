#include "CoordinateTransformNode.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "Port.h"
#include <cmath>
#include "FlowScene.h"
#include "CalibrationManager.h"

CoordinateTransformNode::CoordinateTransformNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("坐标系变换"));
    m_type = MEASUREMENT;
}

void CoordinateTransformNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("结果"), PortDataType::Point);
    addOutputPort(QStringLiteral("坐标"), PortDataType::String);
    registerParams({
        makeStringParam(QStringLiteral("fixtureName"), QString(),
                        QStringLiteral("Fixture 名（空=手填矩阵）")),
        makeBoolParam(QStringLiteral("useFixturePose"), true,
                      QStringLiteral("用 Fixture 匹配位姿作为输入点")),
        makeDoubleParam(QStringLiteral("x"), 0.0, -100000.0, 100000.0, QStringLiteral("X"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("y"), 0.0, -100000.0, 100000.0, QStringLiteral("Y"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("m11"), 1.0, -1000.0, 1000.0, QStringLiteral("M11")),
        makeDoubleParam(QStringLiteral("m12"), 0.0, -1000.0, 1000.0, QStringLiteral("M12")),
        makeDoubleParam(QStringLiteral("m13"), 0.0, -100000.0, 100000.0, QStringLiteral("M13 (Tx)")),
        makeDoubleParam(QStringLiteral("m21"), 0.0, -1000.0, 1000.0, QStringLiteral("M21")),
        makeDoubleParam(QStringLiteral("m22"), 1.0, -1000.0, 1000.0, QStringLiteral("M22")),
        makeDoubleParam(QStringLiteral("m23"), 0.0, -100000.0, 100000.0, QStringLiteral("M23 (Ty)")),
    });
    setParamTooltip(QStringLiteral("fixtureName"),
                    QStringLiteral("取位姿的 Fixture 名称；留空表示手填变换矩阵"));
    setParamTooltip(QStringLiteral("useFixturePose"),
                    QStringLiteral("开启后以 Fixture 的匹配位姿作为输入点"));
    setParamTooltip(QStringLiteral("x"),
                    QStringLiteral("待变换点的列坐标（像素）"));
    setParamTooltip(QStringLiteral("y"),
                    QStringLiteral("待变换点的行坐标（像素）"));
    setParamTooltip(QStringLiteral("m11"),
                    QStringLiteral("变换矩阵第 1 行第 1 列元素"));
    setParamTooltip(QStringLiteral("m12"),
                    QStringLiteral("变换矩阵第 1 行第 2 列元素"));
    setParamTooltip(QStringLiteral("m13"),
                    QStringLiteral("变换矩阵第 1 行的平移量 Tx"));
    setParamTooltip(QStringLiteral("m21"),
                    QStringLiteral("变换矩阵第 2 行第 1 列元素"));
    setParamTooltip(QStringLiteral("m22"),
                    QStringLiteral("变换矩阵第 2 行第 2 列元素"));
    setParamTooltip(QStringLiteral("m23"),
                    QStringLiteral("变换矩阵第 2 行的平移量 Ty"));
    // 结果字段（不进参数面板）：判红时输出端口会被 process() 清空，原因只能留在这里
    m_params[QStringLiteral("transformNote")] = QString();
}

void CoordinateTransformNode::run(bool)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 每轮清原因/输出；失败轮不得保留上一轮变换坐标结果
    m_params[QStringLiteral("transformNote")] = QString();
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    setOutputData(2, QSharedPointer<DataObject>());
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("transformNote")] =
                QStringLiteral("坐标系变换：输入图像尚未初始化");
            m_params[QStringLiteral("moduleStatus")] = false;
            return;
        }
        auto pv = [this](const QString &n, double d) { return m_params.value(n, d).toDouble(); };
        double x = pv(QStringLiteral("x"), 0);
        double y = pv(QStringLiteral("y"), 0);
        double m11 = pv(QStringLiteral("m11"), 1);
        double m12 = pv(QStringLiteral("m12"), 0);
        double m13 = pv(QStringLiteral("m13"), 0);
        double m21 = pv(QStringLiteral("m21"), 0);
        double m22 = pv(QStringLiteral("m22"), 1);
        double m23 = pv(QStringLiteral("m23"), 0);

        const QString fixtureName =
            m_params.value(QStringLiteral("fixtureName")).toString().trimmed();
        if (!fixtureName.isEmpty()) {
            FlowScene *fs = flowSceneRef();
            const FlowFixture fx = fs ? fs->fixture(fixtureName) : FlowFixture();
            const QVector<double> hom =
                fx.hasHom ? fx.hom : CalibrationManager::instance()->homography(fixtureName);
            if (hom.size() != 6) {
                // 手填默认值（m11=m22=1、其余 0）正好是恒等矩阵 ⇒ 继续跑就是"把像素原值
                // 当物理坐标输出且判绿"。声明了要用夹具却没有 6 元矩阵，只能判红，绝不回退手填。
                // R-5：过去只卡 `< 6`，而同一张标定表里还住着 9 元 OpenCV 内参
                // （fx fy cx cy k1 k2 p1 p2 rms）⇒ "够 6"就把 fx/fy/cx/cy/k1/k2 当仿射算，
                // 实测输出 78220.000,23977.620 且判绿。要求**恰好 6 项**才是仿射。
                // U-28：判据与文案只有一份（CalibrationManager::affineLookupMissReason），别再抄第二份。
                m_params[QStringLiteral("transformNote")] = CalibrationManager::affineLookupMissReason(
                    QStringLiteral("坐标系换算"), QStringLiteral("M11..M23"), fixtureName,
                    fs != nullptr, !fx.name.isEmpty(), fx.hasHom, hom.size());
                m_params["moduleStatus"] = false;
                return;
            }
            m11 = hom[0]; m12 = hom[1]; m13 = hom[2];
            m21 = hom[3]; m22 = hom[4]; m23 = hom[5];

            if (m_params.value(QStringLiteral("useFixturePose"), true).toBool() && fx.hasPose) {
                x = fx.poseCol;
                y = fx.poseRow;
            }
        }

        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(m11)
            || !std::isfinite(m12) || !std::isfinite(m13) || !std::isfinite(m21)
            || !std::isfinite(m22) || !std::isfinite(m23)) {
            m_params[QStringLiteral("transformNote")] =
                QStringLiteral("坐标系变换：输入坐标或仿射矩阵参数必须是有限数");
            m_params["moduleStatus"] = false;
            return;
        }
        const double qx = m11 * x + m12 * y + m13;
        const double qy = m21 * x + m22 * y + m23;
        if (!std::isfinite(qx) || !std::isfinite(qy)) {
            m_params[QStringLiteral("transformNote")] =
                QStringLiteral("坐标系变换：变换结果超出有限范围");
            m_params["moduleStatus"] = false;
            return;
        }

        auto ptObj = QSharedPointer<DataObject>::create();
        ptObj->setPoint(QPointF(qx, qy));
        setOutputData(1, ptObj);

        auto strObj = QSharedPointer<DataObject>::create();
        strObj->setType(DataObject::DataType::String);
        strObj->setData(QStringLiteral("变换坐标: (%1, %2)").arg(qx, 0, 'f', 2).arg(qy, 0, 'f', 2));
        setOutputData(2, strObj);

        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("transformNote")] =
            QStringLiteral("坐标系变换失败：") + QString::fromUtf8(e.what());
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("transformNote")] =
            QStringLiteral("坐标系变换失败：") + unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
    }
}
