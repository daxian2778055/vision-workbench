#include "DnnInferNode.h"
#include "NodeResultFields.h"
#include "DnnDetectNode.h"   // 共用 loadClassNames 缓存
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include "DnnNetCache.h"
#include <QMutexLocker>
#include "ProjectPaths.h"   // 179 行：文件路径参数执行侧锚定方案目录
#include <QWidget>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QDir>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>


DnnInferNode::DnnInferNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("ONNX深度学习推理"));
    m_type = IMAGE_PROCESSING;
}

DnnInferNode::~DnnInferNode()
{
    // 析构时清除当前节点的缓存引用
    // 注意：不删除静态缓存，因为其他节点可能也在使用
}


void DnnInferNode::clearNetCache()
{
    // 2026-10-30 r19：模型缓存已统一到 DnnNetCache（按 mtime 键、条目内互斥）
    DnnNetCache::clear();
}

void DnnInferNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("推理结果"), PortDataType::Measure);
    registerParams({
        makeFilePathParam(QStringLiteral("modelPath"), QString(),
                          QStringLiteral("ONNX 模型文件 (.onnx)")),
        makeIntParam(QStringLiteral("inputSize"), 224, 32, 1024,
                     QStringLiteral("输入尺寸（宽=高）")),
        makeStringParam(QStringLiteral("mean"), QStringLiteral("0,0,0"),
                        QStringLiteral("均值（R,G,B）")),
        makeDoubleParam(QStringLiteral("scale"), 1.0 / 255.0, 0.0001, 10.0,
                        QStringLiteral("缩放系数")),
        makeBoolParam(QStringLiteral("swapRB"), true,
                      QStringLiteral("BGR/RGB 交换（HALCON 图为 RGB 序）")),
        makeIntParam(QStringLiteral("topK"), 1, 1, 10, QStringLiteral("输出前 K 个类别")),
        makeFilePathParam(QStringLiteral("classNamesPath"), QString(),
                          QStringLiteral("类别名文件 classes.txt（空则模型同目录）")),
    });
    setParamTooltip(QStringLiteral("modelPath"),
                    QStringLiteral("分类推理模型的 ONNX 文件路径"));
    setParamTooltip(QStringLiteral("inputSize"),
                    QStringLiteral("分类网络输入的正方形边长（像素）"));
    setParamTooltip(QStringLiteral("mean"),
                    QStringLiteral("分类模型前处理的均值（R,G,B 逗号分隔）"));
    setParamTooltip(QStringLiteral("scale"),
                    QStringLiteral("分类模型前处理的缩放系数"));
    setParamTooltip(QStringLiteral("swapRB"),
                    QStringLiteral("分类模型前处理是否交换 BGR 与 RGB 通道"));
    setParamTooltip(QStringLiteral("topK"),
                    QStringLiteral("输出置信度最高的前 K 个类别"));
    setParamTooltip(QStringLiteral("classNamesPath"),
                    QStringLiteral("类别名表 classes.txt 的路径，留空时使用模型同目录下的同名文件"));
    m_params[QStringLiteral("topClass")] = -1;
    m_params[QStringLiteral("topClassName")] = QString();
    m_params[QStringLiteral("topConfidence")] = 0.0;
    m_params[QStringLiteral("lastError")] = QString();
}

void DnnInferNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    m_params[QStringLiteral("topClass")] = -1;
    m_params[QStringLiteral("topConfidence")] = 0.0;
    m_params[QStringLiteral("topClassName")] = QString();
    m_params[QStringLiteral("topKClasses")] = QString();
    m_params[QStringLiteral("lastError")] = QString();
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("DNN 分类：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        const QString modelPath = ProjectPaths::resolveExecutionPath(
            m_params.value(QStringLiteral("modelPath"), QString()).toString()).trimmed();
        if (modelPath.isEmpty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("请设置 ONNX 模型路径");
            m_params["moduleStatus"] = false;
            return;
        }

        // 使用缓存加载模型
        QString netErr;
        std::shared_ptr<DnnNetEntry> entry = DnnNetCache::acquire(modelPath, false, &netErr);
        if (!entry || entry->net.empty()) {
            m_params[QStringLiteral("lastError")] =
                netErr.isEmpty() ? DnnNetCache::textLoadFailed() : netErr;
            m_params["moduleStatus"] = false;
            return;
        }

        const int size = m_params.value(QStringLiteral("inputSize"), 224).toInt();
        const double scale = m_params.value(QStringLiteral("scale"), 1.0 / 255.0).toDouble();
        const bool swapRB = m_params.value(QStringLiteral("swapRB"), true).toBool();
        const QString meanStr = m_params.value(QStringLiteral("mean"), QStringLiteral("0,0,0"))
                                    .toString();
        cv::Scalar mean(0, 0, 0);
        const QStringList parts = meanStr.split(',');
        if (parts.size() == 3) {
            mean = cv::Scalar(parts[0].toDouble(), parts[1].toDouble(), parts[2].toDouble());
        }

        cv::Mat img = OpencvUtil::imageToMatView(input);
        if (img.empty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral(
                "DNN 分类：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        if (img.channels() == 1)
            cv::cvtColor(img, img, cv::COLOR_GRAY2BGR);
        else if (img.channels() == 4)
            cv::cvtColor(img, img, cv::COLOR_BGRA2BGR);

        cv::Mat blob = cv::dnn::blobFromImage(img, scale, cv::Size(size, size), mean,
                                              swapRB, false);
        cv::Mat out;
        {
            QMutexLocker netLocker(&entry->mutex);   // r19 P0-1
            entry->net.setInput(blob);
            out = entry->net.forward();
        }
        // 输出展平为一维向量
        cv::Mat flat = out.reshape(1, 1);
        if (flat.cols < 2) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("模型输出维度异常");
            m_params["moduleStatus"] = false;
            return;
        }
        // softmax
        float mx = -1e30f;
        for (int i = 0; i < flat.cols; ++i)
            mx = std::max(mx, flat.at<float>(0, i));
        std::vector<float> prob(flat.cols);
        float sum = 0.f;
        for (int i = 0; i < flat.cols; ++i) {
            prob[i] = std::exp(flat.at<float>(0, i) - mx);
            sum += prob[i];
        }
        if (sum > 0.f)
            for (auto &p : prob) p /= sum;
        // topK
        const int topK = std::max(1, m_params.value(QStringLiteral("topK"), 1).toInt());
        std::vector<int> idx(prob.size());
        for (size_t i = 0; i < idx.size(); ++i) idx[i] = (int)i;
        std::partial_sort(idx.begin(), idx.begin() + std::min(topK, (int)idx.size()),
                          idx.end(), [&](int a, int b) { return prob[a] > prob[b]; });

        QString clsPath = ProjectPaths::resolveExecutionPath(m_params.value(QStringLiteral("classNamesPath")).toString()).trimmed();
        if (clsPath.isEmpty())
            clsPath = QFileInfo(modelPath).absolutePath() + QStringLiteral("/classes.txt");
        // W1：与检测/计数节点共用带 mtime 的线程安全缓存，不再每帧重读 classes.txt
        const QStringList classNames = DnnDetectNode::loadClassNames(modelPath, clsPath);
        const QString className = (idx[0] >= 0 && idx[0] < classNames.size())
            ? classNames[idx[0]] : QString::number(idx[0]);

        m_params[QStringLiteral("topClass")] = idx[0];
        m_params[QStringLiteral("topClassName")] = className;
        m_params[QStringLiteral("topConfidence")] = prob[idx[0]];
        // W1：topK 此前只参与排序，输出恒为 top-1；按 K 个类落盘才与参数/字段名一致
        QStringList topNames;
        const int kCount = std::min(topK, static_cast<int>(idx.size()));
        for (int i = 0; i < kCount; ++i) {
            const int c = idx[static_cast<size_t>(i)];
            topNames.append((c >= 0 && c < classNames.size()) ? classNames[c]
                                                              : QString::number(c));
        }
        m_params[QStringLiteral("topKClasses")] = topNames.join(QLatin1Char('|'));
        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;

        MeasureResult res;
        res.type = QStringLiteral("dnn");
        res.valueName = className.isEmpty() ? QStringLiteral("类别") : className;
        res.valid = true;
        res.value = idx[0];
        res.extraValues = QVector<double>({prob[idx[0]]});
        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);
    } catch (const std::exception &e) {
        VFP_DEBUG << "DnnInferNode error:" << e.what();
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("DNN 分类推理失败：") + QString::fromLocal8Bit(e.what());
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("DNN 分类推理失败：") + unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    }
}

QWidget *DnnInferNode::createParamPanel()
{
    return createAutoParamPanel();
}

void DnnInferNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> DnnInferNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 类别编号/名称/置信度。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("topClass"), QStringLiteral("类别编号"),
                          QString(), 0)
           << resultValue(QStringLiteral("topClassName"), QStringLiteral("类别名称"))
           << resultValue(QStringLiteral("topConfidence"), QStringLiteral("置信度"),
                          QString(), 4)
           << resultValue(QStringLiteral("topKClasses"), QStringLiteral("TopK类别"));
    return fields;
}
