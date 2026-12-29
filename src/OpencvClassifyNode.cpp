#include <QMutex>
#include <QFileInfo>
#include "OpencvClassifyNode.h"
#include "NodeResultFields.h"
#include "ClassifierTrainer.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include "ProjectPaths.h"   // 179 行：文件路径参数执行侧锚定方案目录
#include <QWidget>
#include <opencv2/imgproc.hpp>

OpencvClassifyNode::OpencvClassifyNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("分类推理"));
    m_type = IMAGE_PROCESSING;
}

namespace {

/// 分类模型缓存（r19 P1-7）：键含 mtime 与大小，同路径覆盖换型（即便保留 mtime）也能重载
ClsTrainer::Model cachedClassifyModel(const QString &absPath)
{
    static QMutex s_mu;
    static QString s_key;
    static ClsTrainer::Model s_model;
    const QFileInfo fi(absPath);
    const QString key = fi.exists()
                            ? (fi.absoluteFilePath() + QLatin1Char('|')
                               + QString::number(fi.lastModified().toMSecsSinceEpoch())
                               + QLatin1Char('|') + QString::number(fi.size()))
                            : absPath;
    QMutexLocker<QMutex> locker(&s_mu);
    if (key != s_key) {
        s_model = ClsTrainer::loadModel(absPath.toLocal8Bit().constData());
        s_key = key;
    }
    return s_model;
}

}   // namespace

void OpencvClassifyNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("分类结果"), PortDataType::Measure);
    registerParams({
        makeFilePathParam(QStringLiteral("modelPath"), QString(),
                          QStringLiteral("模型文件 (.yaml，由 OpenCV分类器训练 生成)")),
    });
    setParamTooltip(QStringLiteral("modelPath"),
                    QStringLiteral("分类器模型文件路径（.yaml，由 OpenCV分类器训练 生成）"));
    m_params[QStringLiteral("classId")] = -1;
    m_params[QStringLiteral("className")] = QString();
    m_params[QStringLiteral("confidence")] = 0.0;
    m_params[QStringLiteral("lastError")] = QString();
}

void OpencvClassifyNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    m_params[QStringLiteral("classId")] = -1;
    m_params[QStringLiteral("className")] = QString();
    m_params[QStringLiteral("confidence")] = 0.0;
    m_params[QStringLiteral("lastError")] = QString();
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("分类推理：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        const QString modelPath = ProjectPaths::resolveExecutionPath(
            m_params.value(QStringLiteral("modelPath"), QString()).toString()).trimmed();
        if (modelPath.isEmpty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("请设置模型文件路径");
            m_params["moduleStatus"] = false;
            return;
        }
        // 每轮 loadModel 同一个文件太贵（r19 P1-7）：按 (路径, mtime) 缓存，换文件自动重载
        ClsTrainer::Model m = cachedClassifyModel(modelPath);
        if (!m.loaded) {
            m_params[QStringLiteral("lastError")] = QString::fromUtf8(m.error.c_str());
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat gray = OpencvUtil::imageToMatView(input);
        if (gray.empty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral(
                "分类推理：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        if (gray.depth() != CV_8U) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("分类推理：仅支持 8 位图像（当前输入位深不受支持）");
            m_params["moduleStatus"] = false;
            return;
        }
        if (gray.channels() == 3) cv::cvtColor(gray, gray, cv::COLOR_BGR2GRAY);

        ClsTrainer::PredictResult r = ClsTrainer::predict(m, gray);
        if (!r.ok) {
            m_params[QStringLiteral("lastError")] = QString::fromUtf8(r.error.c_str());
            m_params["moduleStatus"] = false;
            return;
        }
        m_params[QStringLiteral("classId")] = r.classId;
        m_params[QStringLiteral("className")] = QString::fromLocal8Bit(r.className.c_str());
        m_params[QStringLiteral("confidence")] = r.confidence;
        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;

        MeasureResult res;
        res.type = QStringLiteral("classify");
        res.valueName = QStringLiteral("类别");
        res.valid = true;
        res.value = r.classId;
        res.extraValues = QVector<double>({r.confidence});
        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);
    } catch (const std::exception &e) {
        VFP_DEBUG << "OpencvClassifyNode error:" << e.what();
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("分类推理失败：") + QString::fromLocal8Bit(e.what());
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("分类推理失败：") + unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    }
}

QWidget *OpencvClassifyNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvClassifyNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> OpencvClassifyNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 类别编号/名称/置信度。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("classId"), QStringLiteral("类别编号"),
                          QString(), 0)
           << resultValue(QStringLiteral("className"), QStringLiteral("类别名称"))
           << resultValue(QStringLiteral("confidence"), QStringLiteral("置信度"),
                          QString(), 4);
    return fields;
}
