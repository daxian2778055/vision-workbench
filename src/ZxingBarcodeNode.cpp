#include "ZxingBarcodeNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <zxing/ZXingCpp.h>
#include <opencv2/imgproc.hpp>
#include <QWidget>

ZxingBarcodeNode::ZxingBarcodeNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("ZXing条码解码"));
    m_type = SHAPE_ANALYSIS;
}

void ZxingBarcodeNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("解码内容"), PortDataType::String);
    registerParams({
        makeBoolParam(QStringLiteral("tryHarder"), true,
                      QStringLiteral("尝试更努力（对模糊/低对比度条码更鲁棒）")),
    });
    setParamTooltip(QStringLiteral("tryHarder"),
                    QStringLiteral("开启后对模糊或低对比度条码尝试更多解码策略"));
    m_params[QStringLiteral("barcodeText")] = QString();
    m_params[QStringLiteral("barcodeFormat")] = QString();
}

void ZxingBarcodeNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 每轮先清结果与子输出，失败轮不得残留上一轮条码内容或格式
    m_params[QStringLiteral("barcodeText")] = QString();
    m_params[QStringLiteral("barcodeFormat")] = QString();
    m_params[QStringLiteral("lastError")] = QString();
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("ZXing条码解码：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat gray = OpencvUtil::imageToMatView(input);
        if (gray.empty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral(
                "ZXing条码解码：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        // 非 8 位输入的显式拒绝（2026-10-25 复核 P2）：桥接修好后 16 位图会如实返回 CV_16U，
        // 而这里的阈值 0-255 / at<uchar> / 外部 8 位入口都按 8 位写死——静默错值比判红更糟。
        {
            QString depthWhy;
            if (!OpencvUtil::requireGray8(gray, &depthWhy)) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("ZXing条码解码：") + depthWhy;
                m_params["moduleStatus"] = false;
                return;
            }
        }
        if (gray.channels() == 3) {
            cv::cvtColor(gray, gray, cv::COLOR_BGR2GRAY);
        }
        const bool harder = m_params.value(QStringLiteral("tryHarder"), true).toBool();

        // 灰度图 → ZXing ImageView（CV_8UC1，行主序）
        ZXing::ImageView view(gray.data, gray.cols, gray.rows, ZXing::ImageFormat::Lum);
        ZXing::ReaderOptions opts;
        opts.setTryHarder(harder);
        opts.setTryRotate(true);
        // 默认全部格式：一维（EAN/UPC/Code128/Code39/ITF/Codabar）+ 二维（QR/DataMatrix/Aztec/PDF417）
        const auto results = ZXing::ReadBarcodes(view, opts);

        QString text;
        QString fmt;
        if (!results.empty()) {
            const auto &r = results.front();
            text = QString::fromStdString(r.text());
            fmt = QString::fromStdString(ZXing::ToString(r.format()));
        }
        const bool ok = !text.isEmpty();
        if (!ok) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("ZXing条码解码：未识别到条码");
            m_params["moduleStatus"] = false;
            return;
        }

        m_params[QStringLiteral("barcodeText")] = text;
        m_params[QStringLiteral("barcodeFormat")] = fmt;
        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;

        auto strObj = QSharedPointer<DataObject>::create();
        strObj->setType(DataObject::DataType::String);
        strObj->setData(text);
        setOutputData(1, strObj);
    } catch (const std::exception &e) {
        VFP_DEBUG << "ZxingBarcodeNode error:" << e.what();
        m_params[QStringLiteral("barcodeText")] = QString();
        m_params[QStringLiteral("barcodeFormat")] = QString();
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("ZXing条码解码失败：") + QString::fromUtf8(e.what());
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("barcodeText")] = QString();
        m_params[QStringLiteral("barcodeFormat")] = QString();
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("ZXing条码解码失败：") + unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    }
}

QWidget *ZxingBarcodeNode::createParamPanel()
{
    return createAutoParamPanel();
}

void ZxingBarcodeNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> ZxingBarcodeNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 条码内容/条码格式。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("barcodeText"), QStringLiteral("条码内容"))
           << resultValue(QStringLiteral("barcodeFormat"), QStringLiteral("条码格式"));
    return fields;
}
