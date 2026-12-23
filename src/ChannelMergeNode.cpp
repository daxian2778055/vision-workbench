#include "ChannelMergeNode.h"
#include "Port.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/core.hpp>
#include <QWidget>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QComboBox>
#include <QLabel>
#include <QJsonObject>
#include <QSignalBlocker>


ChannelMergeNode::ChannelMergeNode(QObject *parent)
    : HalconNode(parent)
{
}

ChannelMergeNode::~ChannelMergeNode() = default;

void ChannelMergeNode::init()
{
    setName(QStringLiteral("通道合并"));
    m_type = IMAGE_PROCESSING;

    // B2 契约：画布上最多 1 个可见输入点。第 2..4 通道走逻辑槽（inputSlot），
    // 由 setInputBinding 在执行前注入数据，下游用 m_inputData[1..3] 统一读取。
    addInputPort(QStringLiteral("通道 1"));
    addInputSlot(QStringLiteral("通道 2"), PortDataType::Image);
    addInputSlot(QStringLiteral("通道 3"), PortDataType::Image);
    addInputSlot(QStringLiteral("通道 4"), PortDataType::Image);

    addOutputPort(QStringLiteral("输出图像"), PortDataType::Image);

    m_params["moduleStatus"] = false;
}

bool ChannelMergeNode::process()
{
    // 自定义 process() 不经过 HalconNode::process() 的清场：每轮先清空上一轮输出，
    // 避免本轮失败（不足 2 通道等）时下游仍读到上一轮合并图。
    m_outputImage.Clear();
    clearAllOutputData();
    invalidateRoundReasonFields();
    const auto fail = [this](const QString &why) {
        m_params[QStringLiteral("lastError")] = why;
        m_params[QStringLiteral("moduleStatus")] = false;
        return false;
    };
    try {
        QVector<ImageFrame> channels;
        for (int i = 0; i < kMaxChannels; ++i) {
            if (m_inputData.contains(i) && m_inputData[i]) {
                const ImageFrame img = m_inputData[i]->getImage();
                if (img.IsInitialized())
                    channels.append(img);
            }
        }
        if (channels.size() < 2) {
            VFP_DEBUG << "ChannelMergeNode: need at least 2 channels, got" << channels.size();
            const QString why =
                QStringLiteral("通道合并失败：至少需要 2 个通道，实际 %1").arg(channels.size());
            m_params[QStringLiteral("lastError")] = why;
            m_params[QStringLiteral("moduleStatus")] = false;
            return false;
        }
        if (channels.size() > kMaxChannels) {
            const QString why =
                QStringLiteral("通道合并失败：通道数 %1 超出支持范围").arg(channels.size());
            m_params[QStringLiteral("lastError")] = why;
            m_params[QStringLiteral("moduleStatus")] = false;
            return false;
        }

        const cv::Mat &first = channels[0].mat();
        for (const ImageFrame &frame : channels) {
            const cv::Mat &m = frame.mat();
            if (m.size() != first.size() || m.depth() != first.depth() || m.channels() != 1) {
                return fail(QStringLiteral("通道合并失败：输入通道必须同尺寸、同深度且为单通道"));
            }
        }
        // 内部 BGR 约定：3 通道输入按 R/G/B 顺序还原为 BGR；2/4 通道按输入顺序。
        std::vector<cv::Mat> planes;
        planes.reserve(static_cast<size_t>(channels.size()));
        if (channels.size() == 3) {
            planes.push_back(channels[2].mat());
            planes.push_back(channels[1].mat());
            planes.push_back(channels[0].mat());
        } else {
            for (const ImageFrame &frame : channels)
                planes.push_back(frame.mat());
        }
        cv::Mat merged;
        cv::merge(planes, merged);
        if (merged.empty())
            return fail(QStringLiteral("通道合并失败：输出图像为空"));

        const ImageFrame outFrame(merged);
        auto outObj = QSharedPointer<DataObject>::create();
        outObj->setImage(outFrame);
        m_outputData[0] = outObj;
        m_outputImage = outFrame;

        m_params[QStringLiteral("moduleStatus")] = true;
        return true;
    } catch (const std::exception &e) {
        VFP_DEBUG << "ChannelMergeNode error:" << e.what();
        return fail(QStringLiteral("通道合并失败：%1").arg(QString::fromUtf8(e.what())));
    } catch (...) {
        return fail(QStringLiteral("通道合并失败：未知异常"));
    }
}

bool ChannelMergeNode::execute()
{
    return HalconNode::execute();
}

QJsonObject ChannelMergeNode::toJson() const
{
    QJsonObject json = HalconNode::toJson();
    json["executionSuccess"] = m_executionSuccess.load(std::memory_order_relaxed);
    return json;
}

void ChannelMergeNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);
    if (json.contains("executionSuccess")) {
        m_executionSuccess = json["executionSuccess"].toBool();
    }
}

QWidget *ChannelMergeNode::createParamPanel()
{
    QWidget *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    auto *info = new QLabel(QStringLiteral("接 2–4 个单通道输入，合并为多通道图像。\n"
                                           "通道 1 接画布输入点；通道 2/3/4 通过逻辑槽绑定接入，未绑定的通道自动跳过。"));
    info->setWordWrap(true);
    info->setStyleSheet("color: gray; font-size: 11px;");
    layout->addWidget(info);
    return panel;
}

void ChannelMergeNode::updateParamPanel(QWidget *)
{
}
