#include "OpencvCalibNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "CalibrationManager.h"
#include "AppLog.h"
#include <opencv2/calib3d.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <QWidget>

OpencvCalibNode::OpencvCalibNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("相机标定"));
    m_type = SHAPE_ANALYSIS;
}

OpencvCalibNode::~OpencvCalibNode() = default;

void OpencvCalibNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("标定状态"), PortDataType::String);
    addOutputPort(QStringLiteral("内参"), PortDataType::Matrix);
    registerParams({
        makeIntParam(QStringLiteral("patternW"), 9, 2, 50,
                     QStringLiteral("棋盘格内角点数（宽）")),
        makeIntParam(QStringLiteral("patternH"), 6, 2, 50,
                     QStringLiteral("棋盘格内角点数（高）")),
        makeDoubleParam(QStringLiteral("squareSize"), 10.0, 0.01, 1000.0,
                        QStringLiteral("方格边长"), QStringLiteral("mm")),
        makeIntParam(QStringLiteral("requiredFrames"), 10, 3, 100,
                     QStringLiteral("所需有效标定帧数")),
        makeEnumParam(QStringLiteral("detectMethod"), 0,
                      {QStringLiteral("自动（SB 优先）"),
                       QStringLiteral("经典角点检测"),
                       QStringLiteral("仅 SB 检测器")},
                      QStringLiteral("角点检测方式")),
        makeIntParam(QStringLiteral("subpixWindow"), 5, 1, 21,
                     QStringLiteral("亚像素细化窗口半径"), QStringLiteral("px")),
        makeDoubleParam(QStringLiteral("maxReprojError"), 0.0, 0.0, 100.0,
                        QStringLiteral("最大允许重投影误差（0=不校验）"), QStringLiteral("px")),
        makeBoolParam(QStringLiteral("fixPrincipalPoint"), false,
                      QStringLiteral("固定主点（只标定焦距与畸变）")),
        makeBoolParam(QStringLiteral("zeroTangentDist"), false,
                      QStringLiteral("切向畸变置零")),
        // X1：多相机标定时必须给不同相机分配不同的标定键，否则后标定的相机覆盖先标定的内参
        makeStringParam(QStringLiteral("calibKey"), QStringLiteral("cam_params"),
                        QStringLiteral("标定结果键（多相机时每台相机填不同键，与去畸变节点一致）")),
        // X1 复核：持久化与去畸变只支持 K1/K2/P1/P2 四系数；若这里估 K3 会把 K3 只写进
        // 面板展示字段，读侧 D[4] 恒 0 ⇒ 标定/校正模型不一致。默认固定 K3。
        makeBoolParam(QStringLiteral("fixK3"), true,
                      QStringLiteral("固定 K3（仅估 K1/K2/P1/P2，与去畸变侧同模型）")),
    });
    setParamTooltip(QStringLiteral("patternW"),
                    QStringLiteral("棋盘格横向内角点数量"));
    setParamTooltip(QStringLiteral("patternH"),
                    QStringLiteral("棋盘格纵向内角点数量"));
    setParamTooltip(QStringLiteral("squareSize"),
                    QStringLiteral("棋盘格每个方格的边长（毫米）"));
    setParamTooltip(QStringLiteral("requiredFrames"),
                    QStringLiteral("完成标定所需的有效图像帧数"));
    setParamTooltip(QStringLiteral("detectMethod"),
                    QStringLiteral("角点检测方式：0=自动（SB 优先）；1=经典角点检测；2=仅 SB 检测器"));
    setParamTooltip(QStringLiteral("subpixWindow"),
                    QStringLiteral("亚像素角点细化的窗口半径（像素）"));
    setParamTooltip(QStringLiteral("maxReprojError"),
                    QStringLiteral("允许的最大重投影误差（像素，0=不校验）"));
    setParamTooltip(QStringLiteral("fixPrincipalPoint"),
                    QStringLiteral("开启后固定主点，只估计焦距与畸变"));
    setParamTooltip(QStringLiteral("zeroTangentDist"),
                    QStringLiteral("开启后把切向畸变系数置零"));
    setParamTooltip(QStringLiteral("calibKey"),
                    QStringLiteral("标定结果保存的键名（多相机时每台相机填不同键，去畸变节点按同名读取）"));
    setParamTooltip(QStringLiteral("fixK3"),
                    QStringLiteral("开启后固定 K3，只估计 K1/K2/P1/P2 与去畸变侧保持一致"));
    m_params[QStringLiteral("collectedFrames")] = 0;
    m_params[QStringLiteral("calibrated")] = false;
    m_params[QStringLiteral("reprojectionError")] = 0.0;
    m_params[QStringLiteral("framesUsed")] = 0;
    m_params[QStringLiteral("calibImageWidth")] = 0;
    m_params[QStringLiteral("calibImageHeight")] = 0;
    m_params[QStringLiteral("calibK1")] = 0.0;
    m_params[QStringLiteral("calibK2")] = 0.0;
    m_params[QStringLiteral("calibK3")] = 0.0;
    m_params[QStringLiteral("calibP1")] = 0.0;
    m_params[QStringLiteral("calibP2")] = 0.0;
    // 结果字段（不进参数面板）：判红时输出端口会被 process() 清空，原因只能留在这里
    m_params[QStringLiteral("calibNote")] = QString();
}

bool OpencvCalibNode::process()
{
    // 缺图时基类在 run() 之前返回：上一轮成功的内参/误差读数必须先作废。
    clearReadings();
    return HalconNode::process();
}

void OpencvCalibNode::clearReadings()
{
    // calibrated/内参是“本轮结果”：每轮先清零，历史标定保存在 CalibrationManager。
    // 同时清 lastError，保证直接 run() 失败→成功不残留旧原因。
    m_params[QStringLiteral("lastError")] = QString();
    m_params[QStringLiteral("calibrated")] = false;
    m_params[QStringLiteral("framesUsed")] = 0;
    m_params[QStringLiteral("calibImageWidth")] = 0;
    m_params[QStringLiteral("calibImageHeight")] = 0;
    m_params[QStringLiteral("reprojectionError")] = 0.0;
    m_params[QStringLiteral("calibFx")] = 0.0;
    m_params[QStringLiteral("calibFy")] = 0.0;
    m_params[QStringLiteral("calibCx")] = 0.0;
    m_params[QStringLiteral("calibCy")] = 0.0;
    m_params[QStringLiteral("calibK1")] = 0.0;
    m_params[QStringLiteral("calibK2")] = 0.0;
    m_params[QStringLiteral("calibK3")] = 0.0;
    m_params[QStringLiteral("calibP1")] = 0.0;
    m_params[QStringLiteral("calibP2")] = 0.0;
    setOutputData(1, QSharedPointer<DataObject>());
    setOutputData(2, QSharedPointer<DataObject>());
}

void OpencvCalibNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    try {
        clearReadings();
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            const QString why = QStringLiteral("相机标定：缺少输入图像");
            m_params[QStringLiteral("calibNote")] = why;
            m_params["moduleStatus"] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat gray = OpencvUtil::imageToMatView(input);
        if (gray.empty()) {
            // X3：与其余失败路径同口径——判红必须留下可读原因，不能只写一个 false
            m_params[QStringLiteral("calibNote")] =
                QStringLiteral("标定：输入图像无法转换为 OpenCV 矩阵");
            m_params["moduleStatus"] = false;
            m_outputImage.Clear();
            return;
        }
        if (gray.channels() == 3) {
            cv::cvtColor(gray, gray, cv::COLOR_BGR2GRAY);
        }

        const int pw = m_params.value(QStringLiteral("patternW"), 9).toInt();
        const int ph = m_params.value(QStringLiteral("patternH"), 6).toInt();
        const double sq = m_params.value(QStringLiteral("squareSize"), 10.0).toDouble();
        const int required = m_params.value(QStringLiteral("requiredFrames"), 10).toInt();

        // 棋盘格角点检测：优先 SB 检测器（4.5.4+ 新算法，本环境已验证可绕过
        // 旧检测器在大图上的缺陷），失败时回退经典检测器（可由参数强制指定）
        const int detectMethod = m_params.value(QStringLiteral("detectMethod"), 0).toInt();
        const int subpixWindow = m_params.value(QStringLiteral("subpixWindow"), 5).toInt();
        std::vector<cv::Point2f> corners;
        bool found = false;
        if (detectMethod != 1) {
            found = cv::findChessboardCornersSB(gray, cv::Size(pw, ph), corners,
                                                cv::CALIB_CB_NORMALIZE_IMAGE);
        }
        if (!found && detectMethod != 2) {
            found = cv::findChessboardCorners(gray, cv::Size(pw, ph), corners,
                                              cv::CALIB_CB_ADAPTIVE_THRESH | cv::CALIB_CB_NORMALIZE_IMAGE);
        }

        QString status;
        if (found) {
            m_imageSize = cv::Size(gray.cols, gray.rows);
            // 亚像素精化
            cv::Mat refined;
            gray.convertTo(refined, CV_8U);
            const int halfWin = qMax(1, subpixWindow);
            cv::cornerSubPix(refined, corners, cv::Size(halfWin, halfWin), cv::Size(-1, -1),
                             cv::TermCriteria(cv::TermCriteria::EPS | cv::TermCriteria::COUNT, 30, 0.01));
            m_cornerSets.append(corners);

            // 3D 棋盘格点（z=0 平面，单位 mm）
            std::vector<cv::Point3f> objPts;
            for (int r = 0; r < ph; ++r)
                for (int c = 0; c < pw; ++c)
                    objPts.emplace_back(c * sq, r * sq, 0.0f);
            m_objectPoints.append(objPts);

            const int collected = static_cast<int>(m_cornerSets.size());
            m_params[QStringLiteral("collectedFrames")] = collected;
            m_consecutiveFailures = 0;
            status = QStringLiteral("检测到棋盘格（%1/%2 帧）").arg(collected).arg(required);

            // 帧数足够 → 执行标定
            if (collected >= required) {
                QString detail;
                if (performCalibration(&detail)) {
                    status = QStringLiteral("标定完成。%1").arg(detail);
                    m_params[QStringLiteral("calibrated")] = true;
                    // 成功后清采集帧（2026-10-25 复核 P3）：原来只在失败分支清，
                    // 每来一帧继续追加并重新 calibrateCamera，旧场景点会污染新标定。
                    m_cornerSets.clear();
                    // 两个容器必须一起清（2026-10-26 复核）：只清 m_cornerSets 会让下一轮
                    // 攒满帧后 m_objectPoints.size() != m_cornerSets.size() 恒成立 ⇒ 必判失败。
                    // 注意**不要**在这里复位 collectedFrames：那是"当批采集数"的展示值，
                    // 既有用例按成功后仍显示当批帧数断言（复位会误伤，也不符合现场读数习惯）。
                    m_objectPoints.clear();
                    m_params["moduleStatus"] = true;
                    m_params[QStringLiteral("calibNote")] = QString();
                } else {
                    status = QStringLiteral("标定失败: %1").arg(detail);
                    // 判红会清空全部输出端口，原因同步留进 calibNote 供现场查（R-5）
                    m_params[QStringLiteral("calibNote")] = status;
                    // 失败：清空已采集帧，允许重新采集
                    m_cornerSets.clear();
                    m_objectPoints.clear();
                    m_params[QStringLiteral("collectedFrames")] = 0;
                    m_params[QStringLiteral("calibrated")] = false;
                    m_params["moduleStatus"] = false;
                }
            } else {
                m_params["moduleStatus"] = true;
            }
        } else {
            ++m_consecutiveFailures;
            const int collected = static_cast<int>(m_cornerSets.size());
            QString hint;
            if (m_consecutiveFailures >= 10) {
                hint = QStringLiteral("；标定板检测持续失败，请检查：棋盘格内角数与参数一致、"
                                      "图像清晰、棋盘格未超出画面边界（当前 OpenCV 4.13 含 "
                                      "findChessboardCornersSB 鲁棒检测）");
            }
            status = QStringLiteral("未检测到棋盘格（已采集 %1/%2 帧）%3")
                         .arg(collected).arg(required).arg(hint);
            m_params[QStringLiteral("collectedFrames")] = collected;
            m_params[QStringLiteral("calibNote")] = status;
            m_params["moduleStatus"] = false;
        }

        m_outputImage = m_inputImage;

        auto strObj = QSharedPointer<DataObject>::create();
        strObj->setType(DataObject::DataType::String);
        strObj->setData(status);
        setOutputData(1, strObj);
    } catch (const std::exception &e) {
        clearReadings();
        const QString why = QStringLiteral("标定失败: %1").arg(QString::fromUtf8(e.what()));
        m_params[QStringLiteral("lastError")] = why;   // 原因到面板（2026-10-26）
        m_params[QStringLiteral("calibNote")] = why;
        VFP_DEBUG << "OpencvCalibNode error:" << e.what();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    } catch (...) {
        clearReadings();
        const QString why = unknownExceptionReason();
        m_params[QStringLiteral("lastError")] = why;
        m_params[QStringLiteral("calibNote")] = why;
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    }
}

bool OpencvCalibNode::performCalibration(QString *detail)
{
    // X3：每次解算入口先清上一轮的成功读数。失败时 resultDisplayFields 仍会展示这些键，
    // 不先清就会变成"已标定=false + 很小的旧重投影误差/旧内参"，现场误判本次标定质量。
    clearReadings();

    if (m_cornerSets.size() < 3 || m_objectPoints.size() != m_cornerSets.size()) {
        if (detail) *detail = QStringLiteral("有效帧数不足（需 ≥3）");
        return false;
    }

    cv::Mat cameraMatrix = cv::Mat::eye(3, 3, CV_64F);
    cv::Mat distCoeffs = cv::Mat::zeros(8, 1, CV_64F);
    std::vector<cv::Mat> rvecs, tvecs;

    // 用最近检测帧的图像尺寸作为相机分辨率
    if (m_imageSize.width <= 0 || m_imageSize.height <= 0) {
        if (detail) *detail = QStringLiteral("缺少图像尺寸信息");
        return false;
    }
    std::vector<std::vector<cv::Point2f>> corners(m_cornerSets.begin(), m_cornerSets.end());
    std::vector<std::vector<cv::Point3f>> objPts(m_objectPoints.begin(), m_objectPoints.end());

    int flags = 0;
    if (m_params.value(QStringLiteral("fixPrincipalPoint"), false).toBool())
        flags |= cv::CALIB_FIX_PRINCIPAL_POINT;
    if (m_params.value(QStringLiteral("zeroTangentDist"), false).toBool())
        flags |= cv::CALIB_ZERO_TANGENT_DIST;
    // X1：读侧 OpencvUndistortNode 的 D 只填 k1/k2/p1/p2，K3 无处存放；
    // 因此无论参数怎么设都必须固定 K3，避免标定模型与校正模型分叉。
    flags |= cv::CALIB_FIX_K3;

    double rms = 0.0;
    try {
        rms = cv::calibrateCamera(objPts, corners, m_imageSize, cameraMatrix, distCoeffs,
                                  rvecs, tvecs, flags);
    } catch (const cv::Exception &e) {
        if (detail) *detail = QStringLiteral("calibrateCamera: %1").arg(QString::fromLocal8Bit(e.what()));
        return false;
    }
    if (!std::isfinite(rms)) {
        if (detail) *detail = QStringLiteral("标定结果无效（重投影误差非有限值）");
        return false;
    }

    // X3：这三个展示键挪到成功路径后再写——放在阈值判定之前会让失败轮重新写上帧数/尺寸，
    // 把入口处的清理覆盖掉，失败轮仍显示上一轮读数。
    // 重投影误差超阈值 ⇒ 判红且不写入单例（避免下游拿到坏内参）
    const double maxReproj = m_params.value(QStringLiteral("maxReprojError"), 0.0).toDouble();
    if (maxReproj > 0.0 && rms > maxReproj) {
        if (detail) {
            *detail = QStringLiteral("重投影误差 %1 px 超过阈值 %2 px（%3 帧）")
                          .arg(rms, 0, 'f', 3)
                          .arg(maxReproj, 0, 'f', 3)
                          .arg(m_cornerSets.size());
        }
        return false;
    }

    // 保存内参（fx, fy, cx, cy, k1, k2, p1, p2, 误差）
    const double fx = cameraMatrix.at<double>(0, 0);
    const double fy = cameraMatrix.at<double>(1, 1);
    const double cx = cameraMatrix.at<double>(0, 2);
    const double cy = cameraMatrix.at<double>(1, 2);
    const double k1 = distCoeffs.at<double>(0);
    const double k2 = distCoeffs.at<double>(1);
    const double p1 = distCoeffs.at<double>(2);
    const double p2 = distCoeffs.at<double>(3);
    const double k3 = distCoeffs.at<double>(4);

    QVector<double> params = {fx, fy, cx, cy, k1, k2, p1, p2, rms};
    // X1：键可由参数指定（多相机隔离），空值回落兼容默认键
    QString calibKey = m_params.value(QStringLiteral("calibKey"), QStringLiteral("cam_params"))
                           .toString().trimmed();
    if (calibKey.isEmpty())
        calibKey = QStringLiteral("cam_params");
    if (!CalibrationManager::instance()->setHomography(calibKey, params)) {
        // R-5：键上已有另一种项数的载荷（例如操作员把 N 点/手眼的 6 元矩阵存成了同键）
        // ⇒ 单例拒绝整条顶掉内参。此时不得继续报"标定成功"。
        const auto held = CalibrationManager::instance()->homography(calibKey).size();
        if (detail)
            *detail = QStringLiteral("标定结果无法存入：键 %1 上已有 %2 项的另一种载荷，本次内参是 9 项")
                          .arg(calibKey).arg(held);
        return false;
    }

    m_params[QStringLiteral("framesUsed")] = static_cast<int>(m_cornerSets.size());
    m_params[QStringLiteral("calibImageWidth")] = m_imageSize.width;
    m_params[QStringLiteral("calibImageHeight")] = m_imageSize.height;
    m_params[QStringLiteral("reprojectionError")] = rms;
    m_params[QStringLiteral("calibFx")] = fx;
    m_params[QStringLiteral("calibFy")] = fy;
    m_params[QStringLiteral("calibCx")] = cx;
    m_params[QStringLiteral("calibCy")] = cy;
    m_params[QStringLiteral("calibK1")] = k1;
    m_params[QStringLiteral("calibK2")] = k2;
    m_params[QStringLiteral("calibK3")] = k3;
    m_params[QStringLiteral("calibP1")] = p1;
    m_params[QStringLiteral("calibP2")] = p2;

    auto matObj = QSharedPointer<DataObject>::create();
    matObj->setType(DataObject::DataType::Matrix);
    matObj->setData(QVariant::fromValue(params));
    setOutputData(2, matObj);

    if (detail)
        *detail = QStringLiteral("重投影误差 %1 px，fx=%2 fy=%3 cx=%4 cy=%5")
                      .arg(rms, 0, 'f', 3)
                      .arg(fx, 0, 'f', 2)
                      .arg(fy, 0, 'f', 2)
                      .arg(cx, 0, 'f', 1)
                      .arg(cy, 0, 'f', 1);
    return true;
}

QWidget *OpencvCalibNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvCalibNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> OpencvCalibNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 标定状态/重投影误差/帧数/内参与畸变系数。
    // 未完成标定时 calibFx 等键不存在，面板自动跳过，不补空行。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("calibrated"), QStringLiteral("已标定"))
           << resultValue(QStringLiteral("reprojectionError"), QStringLiteral("重投影误差"),
                          QStringLiteral("px"), 4)
           << resultValue(QStringLiteral("framesUsed"), QStringLiteral("标定帧数"),
                          QString(), 0)
           << resultValue(QStringLiteral("calibFx"), QStringLiteral("焦距X"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("calibFy"), QStringLiteral("焦距Y"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("calibCx"), QStringLiteral("主点X"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("calibCy"), QStringLiteral("主点Y"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("calibK1"), QStringLiteral("径向畸变K1"),
                          QString(), 6)
           << resultValue(QStringLiteral("calibK2"), QStringLiteral("径向畸变K2"),
                          QString(), 6)
           << resultValue(QStringLiteral("calibK3"), QStringLiteral("径向畸变K3"),
                          QString(), 6)
           << resultValue(QStringLiteral("calibP1"), QStringLiteral("切向畸变P1"),
                          QString(), 6)
           << resultValue(QStringLiteral("calibP2"), QStringLiteral("切向畸变P2"),
                          QString(), 6);
    return fields;
}
