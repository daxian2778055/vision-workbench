#include "WriteFileNode.h"
#include "DataObject.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "ProjectPaths.h"   // 179 行：拾取与执行两侧的方案目录锚定
#include "LargeFileImageStore.h"
#include "ImageFileIO.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QFileDialog>
#include <QFileInfo>
#include <QDateTime>
#include <QDir>
#include <QSignalBlocker>

namespace {

/// 命名占位展开（与「输出图像」同口径）：%yyyyMMdd% 日期、%HHmmss% 时间、%f 帧号、%n 自动序号。
/// 只展开文件名部分（目录里的字面量不动）；帧号取自输入图像的帧信息（未知为 0）。
QString expandFileName(const QString &fileName, const ImageFrame &input)
{
    const QDateTime now = QDateTime::currentDateTime();
    QString name = fileName;
    name.replace(QStringLiteral("%yyyyMMdd%"), now.toString(QStringLiteral("yyyyMMdd")));
    name.replace(QStringLiteral("%HHmmss%"), now.toString(QStringLiteral("HHmmss")));
    name.replace(QStringLiteral("%f"), QString::number(input.frameNumber()));
    return name;
}

/// 解析本轮落盘路径：filePath 为输出路径（可含占位）；namePattern 非空时作为文件名规则，
/// filePath 退为目录（或取其目录部分），扩展名沿用规则里的，缺省补 filePath 的扩展名或 .png。
/// %n 从 001 起找第一个未占用的序号；没有 %n 时按原路径覆盖写（保持旧行为）。
QString resolveOutputPath(const QString &rawPath, const QString &namePattern,
                          const ImageFrame &input, QString *error)
{
    const QString resolved = ProjectPaths::resolveExecutionPath(rawPath);
    if (resolved.isEmpty()) {
        if (error) *error = QStringLiteral("输出路径为空");
        return QString();
    }
    const QFileInfo info(resolved);
    const QString dir = info.path();
    QString fileName = info.fileName();
    const QString pattern = namePattern.trimmed();
    if (!pattern.isEmpty()) {
        QString name = pattern;
        const QString lower = name.toLower();
        const bool hasImageExt = lower.endsWith(QStringLiteral(".png"))
                                 || lower.endsWith(QStringLiteral(".bmp"))
                                 || lower.endsWith(QStringLiteral(".jpg"))
                                 || lower.endsWith(QStringLiteral(".jpeg"))
                                 || lower.endsWith(QStringLiteral(".tif"))
                                 || lower.endsWith(QStringLiteral(".tiff"));
        if (!hasImageExt) {
            const QString ext = info.suffix();
            name += QLatin1Char('.') + (ext.isEmpty() ? QStringLiteral("png") : ext);
        }
        fileName = name;
    }
    fileName = expandFileName(fileName, input);
    // 清掉路径分隔符，避免命名规则越出输出目录
    fileName.remove(QLatin1Char('/'));
    fileName.remove(QLatin1Char('\\'));
    if (fileName.isEmpty()) {
        if (error) *error = QStringLiteral("输出文件名为空");
        return QString();
    }
    const QDir targetDir(dir);
    if (!fileName.contains(QStringLiteral("%n")))
        return targetDir.filePath(fileName);
    constexpr int kMaxSeq = 99999;
    const auto padded = [](int seq) {
        return QString::number(seq).rightJustified(3, QLatin1Char('0'));
    };
    for (int seq = 1; seq <= kMaxSeq; ++seq) {
        const QString candidate =
            targetDir.filePath(QString(fileName).replace(QStringLiteral("%n"), padded(seq)));
        if (!QFileInfo::exists(candidate))
            return candidate;
    }
    if (error) *error = ImageFileIO::nameSequenceExhaustedReason();
    return QString();
}

} // namespace

WriteFileNode::WriteFileNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("\u5199\u5165\u6587\u4EF6"));
    m_type = OUTPUT;
}

void WriteFileNode::init()
{
    HalconNode::init();
    m_params[QStringLiteral("filePath")] = QStringLiteral("output.png");
    m_params[QStringLiteral("namePattern")] = QString();
    // 保留手写“路径 + 浏览”面板；声明用于配置版本、加载校验和控件契约扫描。
    registerParams({makeFilePathParam(QStringLiteral("filePath"), QStringLiteral("output.png"),
                                       QStringLiteral("输出文件路径")),
                    makeStringParam(QStringLiteral("namePattern"), QString(),
                                    QStringLiteral("命名规则"))});
    setParamTooltip(QStringLiteral("filePath"),
                    QStringLiteral("输出文件路径；相对路径按方案目录解析，文件名部分同样支持占位符"));
    setParamTooltip(QStringLiteral("namePattern"),
                    QStringLiteral("可用占位：%yyyyMMdd%、%HHmmss%、%f（帧号）、%n（自动序号）；"
                                   "留空则直接用输出路径（路径里的文件名同样支持占位）"));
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
        const ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("写入文件：缺少输入图像");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat src = OpencvUtil::imageToMatView(input);
        if (src.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("写入文件：输入图像无法转换为 OpenCV 矩阵");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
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

        QString pathError;
        const QString path = resolveOutputPath(
            m_params.value(QStringLiteral("filePath")).toString(),
            m_params.value(QStringLiteral("namePattern")).toString(), input, &pathError);
        if (path.isEmpty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("写入文件：%1").arg(pathError.isEmpty() ? QStringLiteral("输出路径无效")
                                                                      : pathError);
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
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
        QString why;
        if (!ImageFileIO::write(path, src, &why)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("写入文件未完成：%1（原因：%2）").arg(path, why);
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
    auto *patternEdit = new QLineEdit(formHost);
    patternEdit->setObjectName(QStringLiteral("namePattern"));
    patternEdit->setPlaceholderText(QStringLiteral("留空=用输出路径的文件名"));
    patternEdit->setToolTip(QStringLiteral("可用占位：%yyyyMMdd%、%HHmmss%、%f（帧号）、%n（自动序号）"));
    patternEdit->setText(m_params.value(QStringLiteral("namePattern")).toString());
    form->addRow(QStringLiteral("命名规则:"), patternEdit);
    layout->addWidget(formHost);

    connect(le, &QLineEdit::editingFinished, this, [this, le]() {
        setParam(QStringLiteral("filePath"), le->text());
    });
    connect(patternEdit, &QLineEdit::editingFinished, this, [this, patternEdit]() {
        setParam(QStringLiteral("namePattern"), patternEdit->text());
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
    if (auto *pe = panel->findChild<QLineEdit *>(QStringLiteral("namePattern"))) {
        QSignalBlocker b(pe);
        pe->setText(m_params.value(QStringLiteral("namePattern")).toString());
    }
}
