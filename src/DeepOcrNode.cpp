#include "DeepOcrNode.h"
#include "DeepOcrClient.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "AppLog.h"
#include <QWidget>

DeepOcrNode::DeepOcrNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("HALCON DeepOCR"));
    m_type = SHAPE_ANALYSIS;
}

void DeepOcrNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("识别文本"), PortDataType::String);
    addOutputPort(QStringLiteral("OCR结果"), PortDataType::Measure);
    registerParams({
        makeEnumParam(QStringLiteral("mode"), 0,
                      {QStringLiteral("auto"), QStringLiteral("detection"),
                       QStringLiteral("recognition")},
                      QStringLiteral("模式：auto=检测+识别；detection=只定位文字；recognition=只识别裁剪文字")),
        makeEnumParam(QStringLiteral("runtime"), 0,
                      {QStringLiteral("cpu"), QStringLiteral("auto")},
                      QStringLiteral("推理设备（无 GPU 环境用 cpu）")),
        makeDoubleParam(QStringLiteral("minConfidence"), 0.3, 0.0, 1.0,
                        QStringLiteral("最低置信度（低于此值的词丢弃）")),
        makeIntParam(QStringLiteral("minWordLength"), 0, 0, 50,
                     QStringLiteral("最短词长度（0=不限）")),
        makeIntParam(QStringLiteral("maxWords"), 0, 0, 10000,
                     QStringLiteral("最多输出词数（0=不限）")),
        makeStringParam(QStringLiteral("joinSeparator"), QStringLiteral(" "),
                        QStringLiteral("词间分隔符")),
    });
    setParamTooltip(QStringLiteral("mode"),
                    QStringLiteral("识别模式：auto=检测加识别；detection=只定位文字；recognition=只识别裁剪文字"));
    setParamTooltip(QStringLiteral("runtime"),
                    QStringLiteral("推理设备：cpu 或 auto"));
    setParamTooltip(QStringLiteral("minConfidence"),
                    QStringLiteral("置信度低于它的词会被丢弃"));
    setParamTooltip(QStringLiteral("minWordLength"),
                    QStringLiteral("最短词长度，短于它的词被丢弃（0=不限）"));
    setParamTooltip(QStringLiteral("maxWords"),
                    QStringLiteral("最多输出的词数（0=不限）"));
    setParamTooltip(QStringLiteral("joinSeparator"),
                    QStringLiteral("输出文本里词与词之间的分隔符"));
    m_params[QStringLiteral("ocrText")] = QString();
    m_params[QStringLiteral("ocrCount")] = 0;
    m_params[QStringLiteral("ocrConfidence")] = 0.0;
    m_params[QStringLiteral("ocrAvgConfidence")] = 0.0;
    m_params[QStringLiteral("ocrRawWordCount")] = 0;
    m_params[QStringLiteral("lastError")] = QString();
}

void DeepOcrNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    m_params[QStringLiteral("ocrText")] = QString();
    m_params[QStringLiteral("ocrCount")] = 0;
    m_params[QStringLiteral("ocrConfidence")] = 0.0;
    m_params[QStringLiteral("ocrAvgConfidence")] = 0.0;
    m_params[QStringLiteral("ocrRawWordCount")] = 0;
    m_params[QStringLiteral("lastError")] = QString();
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    setOutputData(2, QSharedPointer<DataObject>());
    try {
        const ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("HALCON DeepOCR：缺少输入图像");
            m_params[QStringLiteral("moduleStatus")] = false;
            return;
        }
        const int modeIdx = m_params.value(QStringLiteral("mode"), 0).toInt();
        const QString mode = (modeIdx == 1)   ? QStringLiteral("detection")
                             : (modeIdx == 2) ? QStringLiteral("recognition")
                                              : QStringLiteral("auto");
        const int runtimeIdx = m_params.value(QStringLiteral("runtime"), 0).toInt();
        const QString runtime =
            (runtimeIdx == 1) ? QStringLiteral("auto") : QStringLiteral("cpu");
        const double minConf =
            m_params.value(QStringLiteral("minConfidence"), 0.3).toDouble();
        const int minWordLength = m_params.value(QStringLiteral("minWordLength"), 0).toInt();
        const int maxWords = m_params.value(QStringLiteral("maxWords"), 0).toInt();
        const QString separator =
            m_params.value(QStringLiteral("joinSeparator"), QStringLiteral(" ")).toString();

        // 唯一触碰 HALCON 的入口：核心经纯 JSON 客户端按需加载可选插件。
        const DeepOcrRawResult raw = DeepOcrClient::recognize(input, mode, runtime);
        if (!raw.ok) {
            m_params[QStringLiteral("lastError")] = raw.error;
            m_params[QStringLiteral("moduleStatus")] = false;
            return;
        }

        // 解析/过滤口径保持旧节点一致（置信度缺失时不过滤、零词判红）。
        QStringList words;
        double confSum = 0.0;
        int confN = 0;
        int rawWordCount = 0;
        bool haveResult = false;
        if (raw.hasDict) {
            if (raw.hasWordKey) {
                const bool hasConfidence =
                    raw.hasConfidence && raw.confidences.size() == raw.words.size();
                double maxConf = 0.0;
                for (int i = 0; i < raw.words.size(); ++i) {
                    const QString w = raw.words.at(i);
                    if (w.isEmpty())
                        continue;
                    ++rawWordCount;
                    const double c = hasConfidence ? raw.confidences.at(i) : 0.0;
                    if (hasConfidence && c < minConf)
                        continue;
                    if (minWordLength > 0 && w.size() < minWordLength)
                        continue;
                    if (maxWords > 0 && words.size() >= maxWords)
                        continue;
                    words << w;
                    if (hasConfidence) {
                        confSum += c;
                        ++confN;
                        maxConf = (c > maxConf) ? c : maxConf;
                    }
                }
                m_params[QStringLiteral("ocrConfidence")] = maxConf;
                haveResult = (rawWordCount > 0);
                if (!haveResult) {
                    m_params[QStringLiteral("lastError")] =
                        QStringLiteral("未识别到文字（word 数组为空）");
                }
            } else if (mode == QStringLiteral("recognition")) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("recognition 模式未返回 word 数组");
            } else {
                // detection/auto 没有 word 数组时不得仅凭“非空 dict”判绿：这正是
                // 2026-11-08 复核修过的假绿链。显式 detection 的成功口径要等插件
                // 报告检测框证据后再放开。
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("未返回 word 数组（不得仅凭非空 dict 判成功）");
            }
        }
        if (!haveResult) {
            if (m_params.value(QStringLiteral("lastError")).toString().isEmpty())
                m_params[QStringLiteral("lastError")] = QStringLiteral("OCR 无返回结果");
            m_params[QStringLiteral("moduleStatus")] = false;
            return;
        }

        m_params[QStringLiteral("ocrText")] = words.join(separator);
        m_params[QStringLiteral("ocrCount")] = words.size();
        m_params[QStringLiteral("ocrAvgConfidence")] =
            confN > 0 ? confSum / static_cast<double>(confN) : 0.0;
        m_params[QStringLiteral("ocrRawWordCount")] = rawWordCount;
        m_params[QStringLiteral("moduleStatus")] = true;
        m_outputImage = m_inputImage;

        auto strObj = QSharedPointer<DataObject>::create();
        strObj->setType(DataObject::DataType::String);
        strObj->setData(m_params[QStringLiteral("ocrText")].toString());
        setOutputData(1, strObj);

        MeasureResult res;
        res.type = QStringLiteral("ocr");
        res.valueName = QStringLiteral("词数");
        res.valid = true;
        res.value = words.size();
        res.extraValues = QVector<double>(
            {m_params[QStringLiteral("ocrConfidence")].toDouble(),
             m_params[QStringLiteral("ocrAvgConfidence")].toDouble()});
        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(2, resObj);
    } catch (const std::exception &e) {
        VFP_DEBUG << "DeepOcrNode error:" << e.what();
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("HALCON DeepOCR 失败：") + QString::fromLocal8Bit(e.what());
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("HALCON DeepOCR 失败：") + unknownExceptionReason();
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
    }
}

QWidget *DeepOcrNode::createParamPanel()
{
    return createAutoParamPanel();
}

void DeepOcrNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> DeepOcrNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 识别文本/单词数/置信度。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("ocrText"), QStringLiteral("识别文本"))
           << resultValue(QStringLiteral("ocrCount"), QStringLiteral("单词数"),
                          QString(), 0)
           << resultValue(QStringLiteral("ocrConfidence"), QStringLiteral("置信度"),
                          QString(), 4)
           << resultValue(QStringLiteral("ocrAvgConfidence"), QStringLiteral("平均置信度"),
                          QString(), 4)
           << resultValue(QStringLiteral("ocrRawWordCount"), QStringLiteral("原始词数"),
                          QString(), 0);
    return fields;
}
