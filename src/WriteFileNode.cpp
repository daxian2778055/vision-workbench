#include "WriteFileNode.h"
#include "DataObject.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "ProjectPaths.h"   // 179 行：拾取与执行两侧的方案目录锚定
#include "LargeFileImageStore.h"
#include <opencv2/imgcodecs.hpp>
#include <QVBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QFileDialog>
#include <QSignalBlocker>

using namespace HalconCpp;

WriteFileNode::WriteFileNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("\u5199\u5165\u6587\u4EF6"));
    m_type = OUTPUT;
}

void WriteFileNode::init()
{
    HalconNode::init();
    m_params[QStringLiteral("filePath")] = QStringLiteral("output.png");
    // 保留手写“路径 + 浏览”面板；声明用于配置版本、加载校验和控件契约扫描。
    registerParams({makeFilePathParam(QStringLiteral("filePath"), QStringLiteral("output.png"),
                                       QStringLiteral("输出文件路径"))});
}

void WriteFileNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 直接 run()（测试/嵌入调用）不经过 HalconNode::process() 的每轮清场：
    // 原因与上一轮保存路径先作废，失败轮不得把旧结果说成本轮结果。
    invalidateRoundReasonFields();
    m_params[QStringLiteral("lastSavedPath")] = QString();
    try {
        HImage input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("写入文件：缺少输入图像");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat src = OpencvUtil::himageToMat(input);
        if (src.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("写入文件：输入图像无法转换为 OpenCV 矩阵");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        const QString path = ProjectPaths::resolveExecutionPath(
            m_params.value(QStringLiteral("filePath")).toString());

        // 采集策略·大文件存图（VM 4.4 手册 11.5）：开启后忽略本模块路径，统一攒批写 .dat
        if (LargeFileImageStore *store = LargeFileImageStore::instance(); store->enabled()) {
            QString batchFile;
            QString why;
            if (!store->append(src, fullName(), &batchFile, &why)) {
                m_params[QStringLiteral("lastError")] =
                    LargeFileImageStore::failureMessage(why);
                m_params[QStringLiteral("moduleStatus")] = false;
                m_outputImage.Clear();
                return;
            }
            m_outputImage = m_inputImage;
            m_params[QStringLiteral("lastSavedPath")] =
                batchFile.isEmpty() ? QStringLiteral("（待写入批次）") : batchFile;
            m_params[QStringLiteral("moduleStatus")] = true;
            return;
        }

        // AG4c：cleanPath 字符串判定挡不住方案目录内的 junction/reparse point；
        // 写盘前按真实落点再判一次，防止覆盖方案外、当前用户可写的文件。
        if (!ProjectPaths::isInsideSchemeByCanonical(
                path, ProjectPaths::currentSchemeFilePath())) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("写入文件：目标经目录联接指向方案目录之外，已拒绝写入：%1").arg(path);
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        if (!cv::imwrite(path.toLocal8Bit().constData(), src)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("写入文件失败（路径不可写？）：%1").arg(path);
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        m_outputImage = m_inputImage;
        m_params[QStringLiteral("lastSavedPath")] = path;
        m_params[QStringLiteral("moduleStatus")] = true;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("写入文件异常：%1").arg(QString::fromUtf8(e.what()));
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
    }
}

QWidget *WriteFileNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u5199\u5165\u6587\u4EF6</b>")));

    auto *formHost = new QWidget(panel);
    auto *form = new QFormLayout(formHost);
    form->setContentsMargins(0, 0, 0, 0);
    auto *pathEditor = new QWidget(formHost);
    auto *hb = new QHBoxLayout(pathEditor);
    hb->setContentsMargins(0, 0, 0, 0);
    auto *le = new QLineEdit(pathEditor);
    le->setObjectName(QStringLiteral("filePath"));
    le->setText(m_params.value(QStringLiteral("filePath"), QStringLiteral("output.png")).toString());
    auto *browse = new QPushButton(QStringLiteral("\u6D4F\u89C8\u2026"), pathEditor);
    browse->setProperty("_fileParamName", QStringLiteral("filePath"));
    hb->addWidget(le, 1);
    hb->addWidget(browse);
    form->addRow(QStringLiteral("输出路径:"), pathEditor);
    layout->addWidget(formHost);

    connect(le, &QLineEdit::editingFinished, this, [this, le]() {
        setParam(QStringLiteral("filePath"), le->text());
    });
    connect(browse, &QPushButton::clicked, this, [this, le]() {
        QString p = QFileDialog::getSaveFileName(nullptr,
            QStringLiteral("\u4FDD\u5B58\u56FE\u50CF"),
            le->text(),
            QStringLiteral("PNG (*.png);;\u6240\u6709\u6587\u4EF6 (*)"));
        if (!p.isEmpty()) {
            /// 179 行：方案目录内拾取换相对形态（执行时按方案目录锚定解析）
            p = ProjectPaths::makeSchemeRelativeIfInside(ProjectPaths::currentSchemeFilePath(), p);
            le->setText(p);
            setParam(QStringLiteral("filePath"), p);
        }
    });

    layout->addWidget(new QLabel(QStringLiteral("\u6267\u884C\u65F6\u4F7F\u7528 OpenCV imwrite \u4FDD\u5B58\u56FE\u50CF\u3002\u786E\u4FDD\u8DEF\u5F84\u53EF\u5199\u3002")));
    layout->addStretch();
    return panel;
}

void WriteFileNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *le = panel->findChild<QLineEdit *>(QStringLiteral("filePath"))) {
        QSignalBlocker b(le);
        le->setText(m_params.value(QStringLiteral("filePath"), QStringLiteral("output.png")).toString());
    }
}
