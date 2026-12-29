#include "ModelCache.h"
#include "OpencvFeatureMatchNode.h"
#include "NodeResultFields.h"
#include "OpencvTemplateMatchNode.h"   // 复用 extractTemplatePatch（同一套 ROI→模板块抠取）
#include "OpencvUtil.h"
#include "AppDatabase.h"
#include "FeatureIndex.h"
#include "DataObject.h"
#include "AppLog.h"
#include "FlowScene.h"
#include "ProjectPaths.h"   // 179 行：文件路径参数执行侧锚定方案目录
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include "ImageFileIO.h"
#include <opencv2/features2d.hpp>
#include <opencv2/calib3d.hpp>
#include <QWidget>
#include <QFileInfo>
#include <QDir>
#include <climits>
#include <cmath>
#include <vector>

namespace {

const char *kTag = "OpencvFeatureMatchNode";

cv::Ptr<cv::Feature2D> makeDetector(int idx, int maxFeatures)
{
    const int n = (maxFeatures > 0) ? maxFeatures : INT_MAX;
    if (idx == 1)
        return cv::SIFT::create(n);
    return cv::ORB::create(n);
}

/// FLANN 的树索引不支持二进制描述子（ORB），且样本太少时 KDTree 会直接抛异常；
/// 这两种情形不是"配置错了"，而是"这条路在这个输入上不通"——由调用方写进 matchNote，
/// 不能悄悄换一条路还宣称用的是用户选的那条。
bool flannApplicable(const cv::Mat &a, const cv::Mat &b, QString *reason)
{
    if (a.type() == CV_8U || b.type() == CV_8U) {
        if (reason)
            *reason = QStringLiteral("FLANN 不适用于二进制描述子（ORB）");
        return false;
    }
    if (a.rows < 32 || b.rows < 32) {
        if (reason)
            *reason = QStringLiteral("FLANN 需要两侧各 ≥32 条描述子（实际 %1/%2）").arg(a.rows).arg(b.rows);
        return false;
    }
    return true;
}

void matchWithKnn(const cv::Mat &objDesc, const cv::Mat &sceneDesc, bool useFlann,
                  std::vector<std::vector<cv::DMatch>> *knn, QString *note)
{
    if (useFlann) {
        QString why;
        if (flannApplicable(objDesc, sceneDesc, &why)) {
            try {
                cv::FlannBasedMatcher m(cv::makePtr<cv::flann::KDTreeIndexParams>(5),
                                        cv::makePtr<cv::flann::SearchParams>(50));
                m.knnMatch(objDesc, sceneDesc, *knn, 2);
                return;
            } catch (const cv::Exception &e) {
                why = QStringLiteral("FLANN 抛出异常: %1").arg(QString::fromUtf8(e.err.c_str()));
            }
        }
        if (note)
            *note = why + QStringLiteral(" ⇒ 本跑次改用 BF");
    }
    cv::BFMatcher bf(objDesc.type() == CV_8U ? cv::NORM_HAMMING : cv::NORM_L2);
    bf.knnMatch(objDesc, sceneDesc, *knn, 2);
}

} // namespace

OpencvFeatureMatchNode::OpencvFeatureMatchNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("特征匹配"));
    m_type = SHAPE_ANALYSIS;
}

void OpencvFeatureMatchNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("匹配结果"), PortDataType::Measure);
    registerParams({
        makeFilePathParam(QStringLiteral("templatePath"), QString(),
                          QStringLiteral("模板图像文件 (png/bmp/jpg)")),
        // 参照来源（2026-10-27 少样本接线）：可直接用特征库样本当参照，换型按名字切
        makeEnumParam(QStringLiteral("templateSource"), 0,
                      {QStringLiteral("模板文件"), QStringLiteral("特征库样本")},
                      QStringLiteral("参照来源")),
        makeStringParam(QStringLiteral("librarySampleName"), QString(),
                        QStringLiteral("特征库样本名（参照来源=特征库样本时）")),
        makeBoolParam(QStringLiteral("trainFromImage"), false,
                      QStringLiteral("从图像 ROI 教学特征模板（教学落盘后自动取消勾选）")),
        makeEnumParam(QStringLiteral("detector"), 0,
                      {QStringLiteral("ORB（二进制/快）"), QStringLiteral("SIFT（尺度不变）")},
                      QStringLiteral("特征检测器")),
        makeEnumParam(QStringLiteral("matcher"), 0,
                      {QStringLiteral("暴力匹配 BF"), QStringLiteral("FLANN")},
                      QStringLiteral("描述子匹配器")),
        makeIntParam(QStringLiteral("nFeatures"), 2000, 0, 20000,
                     QStringLiteral("特征点上限（0=不限）")),
        makeDoubleParam(QStringLiteral("ratioThreshold"), 0.75, 0.1, 1.0,
                        QStringLiteral("Lowe 比值阈值")),
        makeIntParam(QStringLiteral("minMatches"), 6, 2, 1000,
                     QStringLiteral("最少候选点对")),
        makeIntParam(QStringLiteral("minInliers"), 5, 2, 1000,
                     QStringLiteral("最少 RANSAC 内点")),
        makeDoubleParam(QStringLiteral("minScore"), 0.3, 0.0, 1.0,
                        QStringLiteral("最低内点率")),
        makeDoubleParam(QStringLiteral("ransacThreshold"), 3.0, 0.5, 20.0,
                        QStringLiteral("RANSAC 阈值"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("roiCenterCol"), 0.0, 0.0, 100000.0,
                        QStringLiteral("模板框中心列"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("roiCenterRow"), 0.0, 0.0, 100000.0,
                        QStringLiteral("模板框中心行"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("roiWidth"), 0.0, 0.0, 100000.0,
                        QStringLiteral("模板框宽（0=自动中心 50%）"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("roiHeight"), 0.0, 0.0, 100000.0,
                        QStringLiteral("模板框高（0=自动中心 50%）"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("roiAngle"), 0.0, -180.0, 180.0,
                        QStringLiteral("模板框角度"), QStringLiteral("°")),
        makeStringParam(QStringLiteral("writeFixtureName"), QString(),
                        QStringLiteral("匹配位姿写入 Fixture 名（空=不写）")),
    });
    setParamTooltip(QStringLiteral("templatePath"),
                    QStringLiteral("特征匹配的模板图像文件路径"));
    setParamTooltip(QStringLiteral("templateSource"),
                    QStringLiteral("参照来源：0=模板文件；1=特征库样本"));
    setParamTooltip(QStringLiteral("librarySampleName"),
                    QStringLiteral("参照来源选特征库样本时使用的样本名"));
    setParamTooltip(QStringLiteral("trainFromImage"),
                    QStringLiteral("开启后从图像 ROI 教学特征模板，落盘后自动取消勾选"));
    setParamTooltip(QStringLiteral("detector"),
                    QStringLiteral("特征检测器：0=ORB（快）；1=SIFT（尺度不变）"));
    setParamTooltip(QStringLiteral("matcher"),
                    QStringLiteral("描述子匹配器：0=暴力匹配 BF；1=FLANN"));
    setParamTooltip(QStringLiteral("nFeatures"),
                    QStringLiteral("最多保留的特征点数量（0=不限）"));
    setParamTooltip(QStringLiteral("ratioThreshold"),
                    QStringLiteral("Lowe 比值阈值，越小筛选越严格"));
    setParamTooltip(QStringLiteral("minMatches"),
                    QStringLiteral("进入 RANSAC 前所需的最少候选点对数"));
    setParamTooltip(QStringLiteral("minInliers"),
                    QStringLiteral("判定匹配成功所需的最少 RANSAC 内点数"));
    setParamTooltip(QStringLiteral("minScore"),
                    QStringLiteral("最低内点率，低于它判匹配失败"));
    setParamTooltip(QStringLiteral("ransacThreshold"),
                    QStringLiteral("RANSAC 重投影误差阈值（像素）"));
    setParamTooltip(QStringLiteral("roiCenterCol"),
                    QStringLiteral("模板框中心的列坐标（像素）"));
    setParamTooltip(QStringLiteral("roiCenterRow"),
                    QStringLiteral("模板框中心的行坐标（像素）"));
    setParamTooltip(QStringLiteral("roiWidth"),
                    QStringLiteral("模板框宽度（像素；0=自动取图像中心 50%）"));
    setParamTooltip(QStringLiteral("roiHeight"),
                    QStringLiteral("模板框高度（像素；0=自动取图像中心 50%）"));
    setParamTooltip(QStringLiteral("roiAngle"),
                    QStringLiteral("模板框旋转角度（度）"));
    setParamTooltip(QStringLiteral("writeFixtureName"),
                    QStringLiteral("把匹配位姿写入该 Fixture（留空不写）"));
    m_params[QStringLiteral("matchRow")] = 0.0;
    m_params[QStringLiteral("matchCol")] = 0.0;
    m_params[QStringLiteral("matchScore")] = 0.0;
    m_params[QStringLiteral("matchAngle")] = 0.0;
    m_params[QStringLiteral("matchScale")] = 1.0;
    m_params[QStringLiteral("templateKeypoints")] = 0;
    m_params[QStringLiteral("sceneKeypoints")] = 0;
    m_params[QStringLiteral("candidateMatches")] = 0;
    m_params[QStringLiteral("inlierCount")] = 0;
    m_params[QStringLiteral("trainStatus")] = QString();
    m_params[QStringLiteral("matchNote")] = QString();
}

RoiShape OpencvFeatureMatchNode::geometryRoi() const
{
    const double w = m_params.value(QStringLiteral("roiWidth"), 0.0).toDouble();
    const double h = m_params.value(QStringLiteral("roiHeight"), 0.0).toDouble();
    if (w <= 1 || h <= 1)
        return RoiShape();
    RoiShape s;
    s.type = RoiType::RotatedRect;
    s.width = w;
    s.height = h;
    s.angleDeg = m_params.value(QStringLiteral("roiAngle"), 0.0).toDouble();
    s.p1 = QPointF(m_params.value(QStringLiteral("roiCenterCol"), 0.0).toDouble(),
                   m_params.value(QStringLiteral("roiCenterRow"), 0.0).toDouble());
    return s;
}

void OpencvFeatureMatchNode::applyGeometryRoi(const RoiShape &shape)
{
    if (shape.type == RoiType::None) {
        setParam(QStringLiteral("roiWidth"), 0);
        setParam(QStringLiteral("roiHeight"), 0);
        setParam(QStringLiteral("roiAngle"), 0.0);
        return;
    }
    double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0, ang = 0.0;
    if (shape.type == RoiType::RotatedRect) {
        cx = shape.p1.x();
        cy = shape.p1.y();
        w = shape.width;
        h = shape.height;
        ang = shape.angleDeg;
    } else if (shape.type == RoiType::Rect) {
        // Rect 只带两角点，宽高须由轴对齐包围盒算出（直接读 shape.width 会存成 0）
        const QRectF box = roiAxisAlignedBounds(shape);
        cx = box.center().x();
        cy = box.center().y();
        w = box.width();
        h = box.height();
    } else {
        return;
    }
    if (w <= 1 || h <= 1)
        return;
    setParam(QStringLiteral("roiCenterCol"), cx);
    setParam(QStringLiteral("roiCenterRow"), cy);
    setParam(QStringLiteral("roiWidth"), qMax(1, int(w + 0.5)));
    setParam(QStringLiteral("roiHeight"), qMax(1, int(h + 0.5)));
    setParam(QStringLiteral("roiAngle"), ang);
    // 训练必须由模块窗的「训练模板」显式触发（与 OpencvTemplateMatchNode 口径一致）。
    // 以前在这里自动置 trainFromImage=true，导致主画布上画/拖一次 ROI 就会在下一轮
    // run() 里裁图并覆写模板文件，用户从未点过训练。
}

void OpencvFeatureMatchNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 直接 run()（测试/嵌入调用）不经过 HalconNode::process() 的每轮清场：先作废上一轮
    // 原因字段并复位匹配读数，失败/早退轮不得把上一轮的命中留在结果里。
    invalidateRoundReasonFields();
    m_params[QStringLiteral("matchRow")] = 0.0;
    m_params[QStringLiteral("matchCol")] = 0.0;
    m_params[QStringLiteral("matchScore")] = 0.0;
    m_params[QStringLiteral("matchAngle")] = 0.0;
    m_params[QStringLiteral("matchScale")] = 1.0;
    m_params[QStringLiteral("templateKeypoints")] = 0;
    m_params[QStringLiteral("sceneKeypoints")] = 0;
    m_params[QStringLiteral("candidateMatches")] = 0;
    m_params[QStringLiteral("inlierCount")] = 0;

    const auto fail = [this](const QString &why) {
        m_params[QStringLiteral("matchNote")] = why;
        // 原因键（2026-10-26 复核）：面板要能看到为什么红
        m_params[QStringLiteral("lastError")] = why;
        m_params["moduleStatus"] = false;
        // 执行失败/异常不是“判 NG 但结果有效”，不得让标志残留
        setResultNg(false);
        m_outputImage = m_inputImage;
        setOutputData(1, QSharedPointer<DataObject>());
    };

    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            // 缺图必须判红并写原因：原来只清输出就返回，直接 run() 时是静默绿灯。
            fail(QStringLiteral("特征匹配：缺少输入图像"));
            m_outputImage.Clear();
            return;
        }
        cv::Mat gray = OpencvUtil::imageToMatView(input);
        if (gray.empty()) {
            fail(QStringLiteral("图像桥接失败（imageToMat 返回空）"));
            return;
        }
        if (gray.channels() == 3)
            cv::cvtColor(gray, gray, cv::COLOR_BGR2GRAY);

        const QString templatePath = ProjectPaths::resolveExecutionPath(
            m_params.value(QStringLiteral("templatePath"), QString()).toString()).trimmed();
        const bool train = m_params.value(QStringLiteral("trainFromImage"), false).toBool();

        cv::Mat tmpl;
        QString wantName;   // 特征库样本名（r19 P1-7 关键点缓存的键用）
        if (train) {
            tmpl = OpencvTemplateMatchNode::extractTemplatePatch(gray, geometryRoi());
            if (tmpl.empty()) {
                const int x = static_cast<int>(gray.cols * 0.25);
                const int y = static_cast<int>(gray.rows * 0.25);
                const int w = std::max(1, static_cast<int>(gray.cols * 0.50));
                const int h = std::max(1, static_cast<int>(gray.rows * 0.50));
                tmpl = gray(cv::Rect(x, y, w, h)).clone();
            }
            if (!templatePath.isEmpty()) {
                QFileInfo fi(templatePath);
                if (!fi.dir().exists())
                    QDir().mkpath(fi.absolutePath());
                const bool saved = ImageFileIO::write(templatePath, tmpl);
                m_params[QStringLiteral("trainStatus")] =
                    saved ? QStringLiteral("已教学并保存: %1").arg(templatePath)
                          : QStringLiteral("模板保存失败: %1").arg(templatePath);
                // 教学是一次性动作：落盘成功后回到匹配模式，此后每轮读文件而不是重教覆写。
                // 走 setParamDirect：run() 里调 setParam 会重启预览定时器，形成自激。
                if (!saved) {
                    // 教学落盘失败必须判红（2026-10-26 复核）：这是第三个"从图教学并落盘"的节点，
                    // 原来只写 trainStatus 就继续匹配，现场以为模板已存。
                    m_params[QStringLiteral("lastError")] =
                        m_params[QStringLiteral("trainStatus")];
                    m_params["moduleStatus"] = false;
                    m_outputImage = m_inputImage;
                    setOutputData(1, QSharedPointer<DataObject>());
                    return;
                }
                setParamDirect(QStringLiteral("trainFromImage"), false);
            } else {
                m_params[QStringLiteral("trainStatus")] = QStringLiteral("已教学（未保存文件）");
            }
        } else if (m_params.value(QStringLiteral("templateSource"), 0).toInt() == 1) {
            // 参照来自特征库样本（2026-10-27 少样本接线）：用样本缩略图当模板，
            // 换型按名字切、不带模板文件；样本没缩略图就明说该怎么办。
            wantName =
                m_params.value(QStringLiteral("librarySampleName")).toString().trimmed();
            if (wantName.isEmpty()) {
                fail(QStringLiteral("参照来源=特征库样本时必须填写样本名"));
                return;
            }
            // 按名取单行（含缩略图）：比整库读完再找名省掉全部图像传输（2026-10-27 P3-4）
            FeatureSample hit = AppDatabase::instance()->loadFeatureSampleByName(wantName);
            if (hit.id < 0) {
                fail(QStringLiteral("特征库里没有名为「%1」的样本").arg(wantName));
                return;
            }
            if (hit.imagePng.isEmpty()) {
                fail(QStringLiteral("样本「%1」没有缩略图（旧入库未存图）——请用「特征检索-入库」重建该样本")
                         .arg(wantName));
                return;
            }
            tmpl = cv::imdecode(std::vector<uchar>(hit.imagePng.begin(), hit.imagePng.end()),
                                cv::IMREAD_GRAYSCALE);
            if (tmpl.empty()) {
                fail(QStringLiteral("样本「%1」的缩略图解码失败").arg(wantName));
                return;
            }
            m_params[QStringLiteral("trainStatus")] =
                QStringLiteral("已加载特征库样本: %1").arg(wantName);
        } else {
            if (templatePath.isEmpty()) {
                fail(QStringLiteral("匹配模式需要设置模板文件路径"));
                return;
            }
            // 每轮 imread 同一个模板（r19 P1-7）
            tmpl = ModelCache::imageFor(templatePath, cv::IMREAD_GRAYSCALE);
            if (tmpl.empty()) {
                fail(QStringLiteral("模板加载失败: %1").arg(templatePath));
                return;
            }
            m_params[QStringLiteral("trainStatus")] =
                QStringLiteral("已加载模板: %1").arg(templatePath);
        }

        if (tmpl.cols < 8 || tmpl.rows < 8) {
            fail(QStringLiteral("模板过小（%1×%2）").arg(tmpl.cols).arg(tmpl.rows));
            return;
        }

        const int detectorIdx = m_params.value(QStringLiteral("detector"), 0).toInt();
        const bool useFlann = (m_params.value(QStringLiteral("matcher"), 0).toInt() == 1);
        const double ratio = m_params.value(QStringLiteral("ratioThreshold"), 0.75).toDouble();
        const double reproj = m_params.value(QStringLiteral("ransacThreshold"), 3.0).toDouble();

        cv::Ptr<cv::Feature2D> f2d =
            makeDetector(detectorIdx, m_params.value(QStringLiteral("nFeatures"), 2000).toInt());
        std::vector<cv::KeyPoint> objKp, sceneKp;
        cv::Mat objDesc, sceneDesc;
        // 模板侧关键点每轮重算太贵（r19 P1-7）：按 (模板键, 检测器, nFeatures) 缓存；
        // 场景侧每帧都在变，照旧现算。
        {
            // 缓存键必须稳定（r19 P1-7）：样本名 > 文件+mtime > **无稳定标识就不缓存**
            //（教学模式 templatePath 为空，键恒定会把上一次的空模板结果串给这一张）。
            QString tmplKey;
            if (!wantName.isEmpty())
                tmplKey = QStringLiteral("db:") + wantName;
            else if (!templatePath.isEmpty()) {
                QFileInfo tfi(templatePath);
                tmplKey = QDir::cleanPath(templatePath) + QLatin1Char('|')
                          + QString::number(tfi.lastModified().toMSecsSinceEpoch());
            }
            // 内容指纹（r19 复核 P2）：样本名/文件+mtime 都不足以反映"图被换了内容"——
            // 同名样本重存后仍会命中旧关键点。用尺寸 + 抽样字节和做第三段键（够区分换图，成本可忽略）。
            if (!tmplKey.isEmpty() && !tmpl.empty()) {
                const size_t total = size_t(tmpl.total()) * size_t(tmpl.channels());
                const uchar *base = tmpl.data;
                quint32 h = 2166136261u;
                const size_t step = qMax<size_t>(1, total / 64);
                for (size_t i = 0; i < total; i += step)
                    h = (h ^ base[i]) * 16777619u;
                tmplKey += QStringLiteral(":%1x%2:%3")
                               .arg(tmpl.cols)
                               .arg(tmpl.rows)
                               .arg(h, 8, 16, QLatin1Char('0'));
            }
            if (tmplKey.isEmpty()) {
                f2d->detectAndCompute(tmpl, cv::noArray(), objKp, objDesc);
            } else {
                ModelCache::keypointsFor(tmplKey, detectorIdx,
                                         m_params.value(QStringLiteral("nFeatures"), 2000).toInt(),
                                         tmpl, &objKp, &objDesc);
            }
        }
        f2d->detectAndCompute(gray, cv::noArray(), sceneKp, sceneDesc);
        m_params[QStringLiteral("templateKeypoints")] = static_cast<int>(objKp.size());
        m_params[QStringLiteral("sceneKeypoints")] = static_cast<int>(sceneKp.size());
        m_params[QStringLiteral("matchNote")] = QString();

        if (objDesc.rows < 2 || sceneDesc.rows < 2) {
            fail(QStringLiteral("特征点不足（模板 %1 / 场景 %2），比值检验至少各需 2 条")
                     .arg(objDesc.rows).arg(sceneDesc.rows));
            return;
        }

        std::vector<std::vector<cv::DMatch>> knn;
        QString note;
        matchWithKnn(objDesc, sceneDesc, useFlann, &knn, &note);
        if (!note.isEmpty())
            m_params[QStringLiteral("matchNote")] = note;

        std::vector<cv::Point2f> objPts, scenePts;
        for (const auto &pair : knn) {
            if (pair.size() < 2 || pair[0].distance >= ratio * pair[1].distance)
                continue;
            const cv::KeyPoint &a = objKp[pair[0].queryIdx];
            const cv::KeyPoint &b = sceneKp[pair[0].trainIdx];
            objPts.push_back(a.pt);
            scenePts.push_back(b.pt);
        }
        m_params[QStringLiteral("candidateMatches")] = static_cast<int>(objPts.size());

        const int minMatches = m_params.value(QStringLiteral("minMatches"), 6).toInt();
        if (static_cast<int>(objPts.size()) < minMatches) {
            fail(QStringLiteral("比值检验后仅 %1 个点对（下限 %2）").arg(objPts.size()).arg(minMatches));
            return;
        }

        cv::Mat inlierMask;
        // 4.x 签名：(from, to, inliers, method, ransacReprojThreshold, ...) —— 掩膜在第 3 位
        const cv::Mat M = cv::estimateAffinePartial2D(objPts, scenePts, inlierMask,
                                                      cv::RANSAC, reproj);
        if (M.empty()) {
            fail(QStringLiteral("相似变换估计失败（点对退化或全部判为外点）"));
            return;
        }
        int inliers = 0;
        for (int i = 0; i < inlierMask.rows; ++i)
            inliers += (inlierMask.at<uchar>(i) != 0);
        m_params[QStringLiteral("inlierCount")] = inliers;

        const double m00 = M.at<double>(0, 0), m01 = M.at<double>(0, 1), m02 = M.at<double>(0, 2);
        const double m10 = M.at<double>(1, 0), m11 = M.at<double>(1, 1), m12 = M.at<double>(1, 2);
        const double scale = std::sqrt(m00 * m00 + m10 * m10);
        // M 把模板映到场景：场景若由 getRotationMatrix2D(+θ) 生成，则 m00=s·cosθ、m01=s·sinθ、
        // m10=−s·sinθ ⇒ θ = atan2(m01, m00)。取 m10 会差一个负号，而本节点的位姿要和
        // OpencvTemplateMatchNode 报同一个角（它回报的就是 getRotationMatrix2D 的输入角），
        // 否则 PositionCorrect 对两种定位节点会朝相反方向纠偏。
        const double angle = std::atan2(m01, m00) * 180.0 / CV_PI;
        const cv::Point2f c(tmpl.cols * 0.5f, tmpl.rows * 0.5f);
        const double col = m00 * c.x + m01 * c.y + m02;
        const double row = m10 * c.x + m11 * c.y + m12;

        const double score = inliers / double(std::max<size_t>(1, objPts.size()));
        const bool valid = inliers >= m_params.value(QStringLiteral("minInliers"), 5).toInt()
                           && score >= m_params.value(QStringLiteral("minScore"), 0.3).toDouble();

        m_params[QStringLiteral("matchRow")] = row;
        m_params[QStringLiteral("matchCol")] = col;
        m_params[QStringLiteral("matchScore")] = score;
        m_params[QStringLiteral("matchAngle")] = angle;
        m_params[QStringLiteral("matchScale")] = scale;
        m_params["moduleStatus"] = valid;
        // 判 NG 但位姿有效：声明“结果 NG”让 process()/执行器保留下游可用输出与读数
        // （与模板匹配/卡尺判 NG 口径一致）；下一轮入口统一复位。
        setResultNg(!valid);
        if (!valid) {
            // 同时必须给出可读原因，不能只红不说为什么；下一轮入口统一作废。
            const QString why =
                QStringLiteral("匹配未达标：内点 %1（下限 %2）、内点率 %3（下限 %4）")
                    .arg(inliers)
                    .arg(m_params.value(QStringLiteral("minInliers"), 5).toInt())
                    .arg(score, 0, 'f', 3)
                    .arg(m_params.value(QStringLiteral("minScore"), 0.3).toDouble(), 0, 'f', 3);
            m_params[QStringLiteral("matchNote")] = why;
            m_params[QStringLiteral("lastError")] = why;
        }

        const QString fixtureName =
            m_params.value(QStringLiteral("writeFixtureName")).toString().trimmed();
        if (!fixtureName.isEmpty() && valid) {
            if (FlowScene *fs = flowSceneRef())
                fs->setFixturePose(fixtureName, row, col, angle, scale);
        }
        m_outputImage = m_inputImage;
        VFP_DEBUG << kTag << (valid ? "定位成功" : "定位失败")
                  << QStringLiteral("候选=%1 内点=%2 得分=%3").arg(objPts.size()).arg(inliers).arg(score);

        MeasureResult res;
        res.type = QStringLiteral("feature");
        res.valueName = QStringLiteral("内点率");
        res.valid = valid;
        res.value = score;
        res.point1 = QPointF(col, row);
        res.extraValues = QVector<double>({row, col, score, angle, scale,
                                          tmpl.cols * scale, tmpl.rows * scale});
        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);
    } catch (const std::exception &e) {
        // 原因只写一次、由 fail 落 lastError（2026-10-26 复核）：此前先写 lastError 再调
        // fail(...)，被 fail 里的 why 覆盖，"非 std::exception"那层信息就丢了。
        VFP_DEBUG << kTag << "error:" << e.what();
        fail(QStringLiteral("异常: %1").arg(QString::fromLocal8Bit(e.what())));
    } catch (...) {
        fail(unknownExceptionReason());
    }
}

QWidget *OpencvFeatureMatchNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvFeatureMatchNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> OpencvFeatureMatchNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 匹配点/分数/角度/尺度 + 特征点统计。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("matchCol"), QStringLiteral("匹配点X"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("matchRow"), QStringLiteral("匹配点Y"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("matchScore"), QStringLiteral("匹配分数"),
                          QString(), 4)
           << resultValue(QStringLiteral("matchAngle"), QStringLiteral("匹配角度"),
                          QStringLiteral("°"), 3)
           << resultValue(QStringLiteral("matchScale"), QStringLiteral("尺度"),
                          QString(), 4)
           << resultValue(QStringLiteral("templateKeypoints"), QStringLiteral("模板特征点数"),
                          QString(), 0)
           << resultValue(QStringLiteral("sceneKeypoints"), QStringLiteral("场景特征点数"),
                          QString(), 0)
           << resultValue(QStringLiteral("candidateMatches"), QStringLiteral("候选匹配数"),
                          QString(), 0)
           << resultValue(QStringLiteral("inlierCount"), QStringLiteral("内点数"),
                          QString(), 0);
    return fields;
}
