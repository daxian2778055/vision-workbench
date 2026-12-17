#include "FindLineNode.h"
#include "DataObject.h"
#include "Port.h"
#include <QPushButton>
#include <QVBoxLayout>
#include <QLabel>
#include <cmath>

using namespace HalconCpp;

FindLineNode::FindLineNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("线段查找"));
    m_type = MEASUREMENT;
}

void FindLineNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("测量结果"), PortDataType::Measure);
    addOutputPort(QStringLiteral("拟合轮廓"), PortDataType::XLD);
    registerParams({
        makeDoubleParam(QStringLiteral("row1"), 100.0, 0.0, 100000.0,
                        QStringLiteral("搜索起点行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("col1"), 100.0, 0.0, 100000.0,
                        QStringLiteral("搜索起点列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("row2"), 200.0, 0.0, 100000.0,
                        QStringLiteral("搜索终点行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("col2"), 200.0, 0.0, 100000.0,
                        QStringLiteral("搜索终点列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("measureLength"), 30.0, 1.0, 1000.0,
                        QStringLiteral("测量长度"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("measureWidth"), 10.0, 1.0, 200.0,
                        QStringLiteral("测量宽度"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("sigma"), 1.0, 0.1, 10.0,
                        QStringLiteral("平滑σ")),
        makeDoubleParam(QStringLiteral("threshold"), 30.0, 0.0, 255.0,
                        QStringLiteral("边缘阈值")),
        makeEnumParam(QStringLiteral("transition"), 0, QStringList{"all", "positive", "negative"},
                      QStringLiteral("边缘极性：全部/暗到亮/亮到暗")),
        makeEnumParam(QStringLiteral("selectMode"), 0, QStringList{"all", "first", "last"},
                      QStringLiteral("边缘选择：全部/第一个/最后一个")),
    });
}

void FindLineNode::run(bool)
{
        HTuple handle;
    bool metroHandleCreated = false;
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("线段查找：输入图像尚未初始化");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        auto pv = [this](const QString &n, double d) { return m_params.value(n, d).toDouble(); };
        const double r1 = pv(QStringLiteral("row1"), 100);
        const double c1 = pv(QStringLiteral("col1"), 100);
        const double r2 = pv(QStringLiteral("row2"), 200);
        const double c2 = pv(QStringLiteral("col2"), 200);
        const double ml = pv(QStringLiteral("measureLength"), 30);
        const double mw = pv(QStringLiteral("measureWidth"), 10);
        const double sg = pv(QStringLiteral("sigma"), 1.0);
        const double th = pv(QStringLiteral("threshold"), 30);
        // OP-054 补漏：非有限搜索线/测量参数不得进入 HALCON 测量模型。
        if (!std::isfinite(r1) || !std::isfinite(c1) || !std::isfinite(r2) || !std::isfinite(c2)
            || !std::isfinite(ml) || !std::isfinite(mw) || !std::isfinite(sg) || !std::isfinite(th)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("线段查找：搜索线/测量参数必须是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        const double searchLen = std::hypot(r2 - r1, c2 - c1);
        if (!std::isfinite(searchLen)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("线段查找：搜索线端点坐标超出可计算范围");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        if (!(searchLen >= 1e-9)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("线段查找：搜索线两端点重合，无法确定搜索方向");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        const QString transition =
            m_params.value(QStringLiteral("transition"), QStringLiteral("all")).toString();
        const QString selectMode =
            m_params.value(QStringLiteral("selectMode"), QStringLiteral("all")).toString();

        CreateMetrologyModel(&handle);
        metroHandleCreated = true;
        HTuple index;
        // HALCON 24.11 签名：GenParamName/GenParamValue 支持 'measure_transition' 等初始参数
        AddMetrologyObjectLineMeasure(handle, r1, c1, r2, c2, ml, mw, sg, th,
                                      "measure_transition",
                                      transition.toStdString().c_str(), &index);
        SetMetrologyObjectParam(handle, index, "measure_select", selectMode.toStdString().c_str());
        SetMetrologyObjectParam(handle, index, "num_measures", 50);
        ApplyMetrologyModel(HImage(m_inputImage), handle);

        HTuple rowB, colB, rowE, colE, score;
        // GenParamValue 需为空元组（HALCON 24.11 参数校验），传 "all" 会抛 #1304
        GetMetrologyObjectResult(handle, index, "all", "row_begin", HTuple(), &rowB);
        GetMetrologyObjectResult(handle, index, "all", "column_begin", HTuple(), &colB);
        GetMetrologyObjectResult(handle, index, "all", "row_end", HTuple(), &rowE);
        GetMetrologyObjectResult(handle, index, "all", "column_end", HTuple(), &colE);
        GetMetrologyObjectResult(handle, index, "all", "score", HTuple(), &score);

        HTuple n;
        TupleLength(score, &n);
        if (n.I() <= 0 || rowB.Length() <= 0 || colB.Length() <= 0
            || rowE.Length() <= 0 || colE.Length() <= 0) {
            if (metroHandleCreated) { try { ClearMetrologyModel(handle); } catch (...) {} metroHandleCreated = false; }
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("线段查找未检测到有效边缘，无法输出直线");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        HTuple ang;
        GetMetrologyObjectResult(handle, index, "all", "angle", HTuple(), &ang);
        if (ang.Length() <= 0 || !std::isfinite(ang.D())
            || !std::isfinite(rowB[0].D()) || !std::isfinite(colB[0].D())
            || !std::isfinite(rowE[0].D()) || !std::isfinite(colE[0].D())
            || !std::isfinite(score[0].D())) {
            if (metroHandleCreated) { try { ClearMetrologyModel(handle); } catch (...) {} metroHandleCreated = false; }
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("线段查找返回的直线参数不是有限数");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        MeasureResult res;
        res.type = QStringLiteral("line");
        res.valueName = QStringLiteral("角度");
        res.valid = true;
        res.value = ang.D() * 180.0 / 3.14159265358979323846;
        res.point1 = QPointF(colB[0].D(), rowB[0].D());
        res.point2 = QPointF(colE[0].D(), rowE[0].D());
        res.extraValues = QVector<double>({rowB[0].D(), colB[0].D(), rowE[0].D(), colE[0].D(),
                                           score[0].D()});
        HObject fitted;
        GetMetrologyObjectResultContour(&fitted, handle, index, "all", 1.0);
        ClearMetrologyModel(handle);
        // 正常清理后立即复位，避免后续 HXLDCont/输出构造抛异常时 catch 再次清理同一句柄。
        metroHandleCreated = false;

        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);

        auto xldObj = QSharedPointer<DataObject>::create();
        xldObj->setHXLDCont(HXLDCont(fitted));
        setOutputData(2, xldObj);

        m_outputImage = m_inputImage;
    } catch (const HException &e) {
        if (metroHandleCreated) { try { ClearMetrologyModel(handle); } catch (...) {} metroHandleCreated = false; }
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("线段查找执行异常：%1")
                .arg(QString::fromStdString(e.ErrorMessage().Text()));
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
        m_params["moduleStatus"] = false;
    }
}

RoiShape FindLineNode::geometryRoi() const
{
    RoiShape s;
    const double r1 = m_params.value(QStringLiteral("row1"), 0.0).toDouble();
    const double c1 = m_params.value(QStringLiteral("col1"), 0.0).toDouble();
    const double r2 = m_params.value(QStringLiteral("row2"), 0.0).toDouble();
    const double c2 = m_params.value(QStringLiteral("col2"), 0.0).toDouble();
    if (r1 == 0.0 && c1 == 0.0 && r2 == 0.0 && c2 == 0.0) {
        return s;   // 四个值全 0 = 还没设置过（含"清除几何"之后）：不显示
    }
    s.type = RoiType::Line;
    s.p1 = QPointF(c1, r1);   // x=列, y=行
    s.p2 = QPointF(c2, r2);
    return s;
}

void FindLineNode::applyGeometryRoi(const RoiShape &shape)
{
    // 「清除几何」：搜索线是**必需**参数，归零而不是留旧值——节点随后会以"区域无效"明确失败，
    // 比悄悄沿用上一次的搜索线安全得多。
    if (shape.type == RoiType::None) {
        setParam(QStringLiteral("row1"), 0.0);
        setParam(QStringLiteral("col1"), 0.0);
        setParam(QStringLiteral("row2"), 0.0);
        setParam(QStringLiteral("col2"), 0.0);
        return;
    }
    if (shape.type != RoiType::Line) {
        return;
    }
    setParam(QStringLiteral("col1"), shape.p1.x());
    setParam(QStringLiteral("row1"), shape.p1.y());
    setParam(QStringLiteral("col2"), shape.p2.x());
    setParam(QStringLiteral("row2"), shape.p2.y());
}

QWidget *FindLineNode::createParamPanel()
{
    auto *panel = createAutoParamPanel();
    auto *layout = panel->findChild<QVBoxLayout *>();
    if (!layout) layout = new QVBoxLayout(panel);
    auto *btn = new QPushButton(QStringLiteral("在画布上设置搜索区域"));
    connect(btn, &QPushButton::clicked, this, &FindLineNode::roiPickRequested);
    layout->addWidget(btn);
    auto *tip = new QLabel(QStringLiteral("<i>提示：点击后在图像视图上拖拽绘制搜索线/圆，"
                                          "松手后自动写回坐标参数。</i>"));
    tip->setWordWrap(true);
    layout->addWidget(tip);
    layout->addStretch();
    return panel;
}

void FindLineNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}
