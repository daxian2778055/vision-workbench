#include "ChannelSplitNode.h"
#include "Port.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <QWidget>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QComboBox>
#include <QLabel>
#include <QJsonObject>
#include <QSignalBlocker>
#include <QPointer>
#include <QTimer>


ChannelSplitNode::ChannelSplitNode(QObject *parent)
    : HalconNode(parent)
{
}

ChannelSplitNode::~ChannelSplitNode() = default;

void ChannelSplitNode::init()
{
    setName(QStringLiteral("通道拆分"));
    m_type = IMAGE_PROCESSING;

    addInputPort(QStringLiteral("输入图像"));

    // 主端口（通道 1）+ 3 个逻辑子输出（通道 2/3/4）
    addOutputPort(QStringLiteral("通道 1"), PortDataType::Image);
    addOutputPort(QStringLiteral("通道 2"), PortDataType::Image);
    addOutputPort(QStringLiteral("通道 3"), PortDataType::Image);
    addOutputPort(QStringLiteral("通道 4"), PortDataType::Image);

    m_params["colorSpace"] = 0;
    m_params["moduleStatus"] = false;

    registerParams({
        makeEnumParam(QStringLiteral("colorSpace"), 0,
                      {QStringLiteral("RGB（红/绿/蓝）"), QStringLiteral("HSV（色相/饱和度/明度）")},
                      QStringLiteral("色彩空间"))
    });
    setParamTooltip(QStringLiteral("colorSpace"),
                    QStringLiteral("拆分前图像所处的色彩空间：RGB 拆成红/绿/蓝，HSV 拆成色相/饱和度/明度"));
}

bool ChannelSplitNode::process()
{
    // 自定义 process() 不经过 HalconNode::process() 的清场：每轮先清空全部通道输出，
    // 避免本轮失败时下游仍读到上一轮通道数据。
    m_outputImage.Clear();
    clearAllOutputData();
    invalidateRoundReasonFields();
    const auto fail = [this](const QString &why) {
        m_params[QStringLiteral("lastError")] = why;
        m_params[QStringLiteral("moduleStatus")] = false;
        return false;
    };
    try {
        ImageFrame inputImage;
        if (m_inputData.contains(0) && m_inputData[0])
            inputImage = m_inputData[0]->getImage();
        if (!inputImage.IsInitialized()) {
            VFP_DEBUG << "ChannelSplitNode: no valid input image";
            return fail(QStringLiteral("通道拆分失败：无有效输入图像"));
        }

        const cv::Mat &src = inputImage.mat();
        const int ch = src.channels();
        if (src.empty() || ch <= 0) {
            return fail(QStringLiteral("通道拆分失败：输入图像为空"));
        }
        const int colorSpace = getParam(QStringLiteral("colorSpace")).toInt();

        // HSV 需要恰好 3 通道；超过上限也不能静默截断。
        if (colorSpace == 1 && ch != 3) {
            VFP_DEBUG << "ChannelSplitNode: HSV requires exactly 3 channels, got" << ch;
            const QString why = QStringLiteral("通道拆分失败：HSV 需要恰好 3 通道，实际 %1").arg(ch);
            m_params[QStringLiteral("lastError")] = why;
            m_params[QStringLiteral("moduleStatus")] = false;
            return false;
        }
        if (ch > kMaxChannels) {
            VFP_DEBUG << "ChannelSplitNode: too many channels:" << ch;
            const QString why =
                QStringLiteral("通道拆分失败：通道数 %1 超过上限 %2").arg(ch).arg(kMaxChannels);
            m_params[QStringLiteral("lastError")] = why;
            m_params[QStringLiteral("moduleStatus")] = false;
            return false;
        }

        // 内部 ImageFrame 为 BGR 约定；对外通道命名沿用「RGB（红/绿/蓝）」：
        // 3 通道按 R/G/B 输出（split 顺序 B/G/R 反转）；HSV 直接按 H/S/V 输出。
        cv::Mat work;
        if (colorSpace == 1) {
            cv::cvtColor(src, work, cv::COLOR_BGR2HSV_FULL);
        } else {
            work = src;
        }
        std::vector<cv::Mat> planes;
        cv::split(work, planes);
        const bool reverseRgb = (colorSpace != 1 && ch == 3);
        for (int i = 0; i < ch && i < kMaxChannels; ++i) {
            const int planeIndex = reverseRgb ? (2 - i) : i;
            auto obj = QSharedPointer<DataObject>::create();
            obj->setImage(ImageFrame(planes.at(static_cast<size_t>(planeIndex)).clone()));
            setOutputData(i, obj);
        }
        for (int i = ch; i < kMaxChannels; ++i)
            m_outputData.remove(i);

        m_params[QStringLiteral("moduleStatus")] = true;
        return true;
    } catch (const std::exception &e) {
        VFP_DEBUG << "ChannelSplitNode error:" << e.what();
        return fail(QStringLiteral("通道拆分失败：%1").arg(QString::fromUtf8(e.what())));
    } catch (...) {
        return fail(QStringLiteral("通道拆分失败：未知异常"));
    }
}

bool ChannelSplitNode::execute()
{
    return HalconNode::execute();
}

QJsonObject ChannelSplitNode::toJson() const
{
    QJsonObject json = HalconNode::toJson();
    json["colorSpace"] = QJsonValue::fromVariant(getParam(QStringLiteral("colorSpace")));
    json["executionSuccess"] = m_executionSuccess.load(std::memory_order_relaxed);
    return json;
}

void ChannelSplitNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);
    if (!json.contains(QStringLiteral("params")) && json.contains("colorSpace")) {
        setParam(QStringLiteral("colorSpace"), json.value("colorSpace").toVariant());
    }
    if (json.contains("executionSuccess")) {
        m_executionSuccess = json["executionSuccess"].toBool();
    }
}

QWidget *ChannelSplitNode::createParamPanel()
{
    QWidget *panel = new QWidget();
    auto *layout = new QFormLayout(panel);

    auto *combo = new QComboBox();
    combo->setObjectName(QStringLiteral("colorSpace"));
    combo->addItem(QStringLiteral("RGB（红/绿/蓝）"));
    combo->addItem(QStringLiteral("HSV（色相/饱和度/明度）"));
    combo->setCurrentIndex(getParam(QStringLiteral("colorSpace")).toInt());

    connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
        setParam(QStringLiteral("colorSpace"), idx);
    });

    layout->addRow(QStringLiteral("色彩空间:"), combo);
    return panel;
}

void ChannelSplitNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    auto *combo = panel->findChild<QComboBox *>(QStringLiteral("colorSpace"));
    if (combo) {
        QSignalBlocker blocker(combo);
        combo->setCurrentIndex(getParam(QStringLiteral("colorSpace")).toInt());
    }
}
