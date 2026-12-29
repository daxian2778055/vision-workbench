#include "OpencvQrNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect.hpp>
#include <QWidget>

OpencvQrNode::OpencvQrNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("二维码解码"));
    m_type = SHAPE_ANALYSIS;
}

void OpencvQrNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("解码内容"), PortDataType::String);
    registerParams({
        makeIntParam(QStringLiteral("minMargin"), 0, 0, 100,
                     QStringLiteral("QR 最小边距（像素）")),
    });
    setParamTooltip(QStringLiteral("minMargin"),
                    QStringLiteral("QR 码四周要求的最小静区边距（像素）"));
    m_params[QStringLiteral("qrText")] = QString();
    m_params[QStringLiteral("decodeCount")] = 0;
}

void OpencvQrNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 每轮先清结果与子输出，失败轮不得残留上一轮二维码内容或计数
    m_params[QStringLiteral("qrText")] = QString();
    m_params[QStringLiteral("decodeCount")] = 0;
    m_params[QStringLiteral("lastError")] = QString();
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("二维码解码：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat gray = OpencvUtil::imageToMatView(input);
        if (gray.empty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral(
                "二维码解码：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        QString depthWhy;
        if (!OpencvUtil::requireGray8(gray, &depthWhy)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("二维码解码：") + depthWhy;
            m_params["moduleStatus"] = false;
            return;
        }
        if (gray.channels() == 3) {
            cv::cvtColor(gray, gray, cv::COLOR_BGR2GRAY);
        }
        const int margin = m_params.value(QStringLiteral("minMargin"), 0).toInt();
        cv::QRCodeDetector qr;
        if (margin > 0) {
            qr.setEpsX(margin * 0.01);
            qr.setEpsY(margin * 0.01);
        }

        std::vector<cv::Point> points;
        std::string text = qr.detectAndDecode(gray, points);
        // 小图检测器常失败：放大 4 倍重试（QR 为二值图，最近邻放大不失真）
        if (text.empty() && gray.cols < 200) {
            cv::Mat big;
            cv::resize(gray, big, cv::Size(gray.cols * 4, gray.rows * 4), 0, 0, cv::INTER_NEAREST);
            text = qr.detectAndDecode(big, points);
            if (!text.empty()) {
                for (auto &p : points) {
                    p.x /= 4;
                    p.y /= 4;
                }
            }
        }
        const bool ok = !text.empty();
        if (!ok) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("二维码解码：未识别到二维码");
            m_params["moduleStatus"] = false;
            return;
        }

        m_params[QStringLiteral("qrText")] = QString::fromStdString(text);
        m_params[QStringLiteral("decodeCount")] = 1;
        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;

        // 输出解码内容
        auto strObj = QSharedPointer<DataObject>::create();
        strObj->setType(DataObject::DataType::String);
        strObj->setData(QString::fromStdString(text));
        setOutputData(1, strObj);
    } catch (const std::exception &e) {
        m_params[QStringLiteral("qrText")] = QString();
        m_params[QStringLiteral("decodeCount")] = 0;
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("二维码解码失败：") + QString::fromUtf8(e.what());
        VFP_DEBUG << "OpencvQrNode error:" << e.what();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("qrText")] = QString();
        m_params[QStringLiteral("decodeCount")] = 0;
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("二维码解码失败：") + unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    }
}

QWidget *OpencvQrNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvQrNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> OpencvQrNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 解码内容/解码个数。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("qrText"), QStringLiteral("解码内容"))
           << resultValue(QStringLiteral("decodeCount"), QStringLiteral("解码个数"),
                          QString(), 0);
    return fields;
}
