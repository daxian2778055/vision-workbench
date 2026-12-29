#include "ObjectCountingNode.h"

#include "DataObject.h"
#include "DnnDetectNode.h"
#include "DnnNetCache.h"      // 复用 YOLO 的加载与解码
#include "OpencvUtil.h"
#include "PathSafety.h"
#include "ProjectPaths.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>

ObjectCountingNode::ObjectCountingNode(QObject *parent) : HalconNode(parent)
{
    m_type = OUTPUT;
}

void ObjectCountingNode::init()
{
    HalconNode::init();
    m_tracker.reset();
    resetCounting();

    {
        ParamSpec sp;
        sp.name = QStringLiteral("modelPath");
        sp.type = ParamType::FilePath;
        sp.defaultValue = QString();
        sp.label = QStringLiteral("YOLO ONNX 模型");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("classNamesPath");
        sp.type = ParamType::FilePath;
        sp.defaultValue = QString();
        sp.label = QStringLiteral("类别名文件 classes.txt（空则取模型同目录）");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("inputSize");
        sp.type = ParamType::Int;
        sp.defaultValue = 640;
        sp.minValue = 32;
        sp.maxValue = 2048;
        sp.hasRange = true;
        sp.label = QStringLiteral("网络输入尺寸");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("confThresh");
        sp.type = ParamType::Double;
        sp.defaultValue = 0.25;
        sp.minValue = 0.0;
        sp.maxValue = 1.0;
        sp.hasRange = true;
        sp.label = QStringLiteral("置信度阈值");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("nmsThresh");
        sp.type = ParamType::Double;
        sp.defaultValue = 0.45;
        sp.minValue = 0.0;
        sp.maxValue = 1.0;
        sp.hasRange = true;
        sp.label = QStringLiteral("NMS 阈值");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("lineA_x");
        sp.type = ParamType::Int;
        sp.defaultValue = 200;
        sp.label = QStringLiteral("计数线 A 点 X");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("lineA_y");
        sp.type = ParamType::Int;
        sp.defaultValue = 0;
        sp.label = QStringLiteral("计数线 A 点 Y");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("lineB_x");
        sp.type = ParamType::Int;
        sp.defaultValue = 200;
        sp.label = QStringLiteral("计数线 B 点 X");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("lineB_y");
        sp.type = ParamType::Int;
        sp.defaultValue = 480;
        sp.label = QStringLiteral("计数线 B 点 Y");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("direction");
        sp.type = ParamType::Enum;
        sp.defaultValue = 0;
        sp.enumValues = QStringList{QStringLiteral("双向"), QStringLiteral("A→B 侧"),
                                    QStringLiteral("B→A 侧")};
        sp.label = QStringLiteral("计数方向");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("minHits");
        sp.type = ParamType::Int;
        sp.defaultValue = 3;
        sp.minValue = 1;
        sp.maxValue = 50;
        sp.hasRange = true;
        sp.label = QStringLiteral("确认所需帧数（去抖）");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("maxMissed");
        sp.type = ParamType::Int;
        sp.defaultValue = 15;
        sp.minValue = 1;
        sp.maxValue = 200;
        sp.hasRange = true;
        sp.label = QStringLiteral("允许连续漏检帧数");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("dnnBackend");
        sp.type = ParamType::Enum;
        sp.defaultValue = 0;
        sp.enumValues = QStringList{QStringLiteral("CPU"), QStringLiteral("OpenCL（GPU）")};
        sp.label = QStringLiteral("推理后端");
        sp.tooltip = QStringLiteral("OpenCL 需 OpenCV 支持；无可用设备时自动回退 CPU");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("yoloLayout");
        sp.type = ParamType::Enum;
        sp.defaultValue = 0;
        sp.enumValues = DnnDetectNode::yoloLayoutLabels();
        sp.label = QStringLiteral("输出布局");
        sp.tooltip = QStringLiteral("与导出模型对应：选错会表现为框对了但类别全错");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("resetOnStart");
        sp.type = ParamType::Bool;
        sp.defaultValue = true;
        sp.label = QStringLiteral("每次开始执行时清零累计");
        sp.tooltip = QStringLiteral("按批次计数时保持开启；要跨批次累计就关掉");
        registerParam(sp);
    }
    {
        ParamSpec sp;
        sp.name = QStringLiteral("resetCounter");
        sp.type = ParamType::Bool;
        sp.defaultValue = false;
        sp.label = QStringLiteral("下一次运行前清零累计");
        registerParam(sp);
    }
    // YOLO 前处理参数（2026-10-29 复核 P1-7）：run 一直在读，却从未登记 ⇒ QVariant::toDouble()
    // 把缺省的 scale 读成 0 ⇒ blobFromImage 得到全零 blob ⇒ 永远解不出框，而 moduleStatus
    // 仍写 true（现场=流程成功、计数 0）。默认值与 DnnDetectNode 完全一致。
    registerParam(makeDoubleParam(QStringLiteral("scale"), 1.0 / 255.0, 0.0001, 10.0,
                                  DnnDetectNode::labelScale()));
    registerParam(makeBoolParam(QStringLiteral("swapRB"), true,
                                DnnDetectNode::labelSwapRB()));
    registerParam(makeStringParam(QStringLiteral("mean"), QStringLiteral("0,0,0"),
                                  DnnDetectNode::labelMean()));
    setParamTooltip(QStringLiteral("modelPath"),
                    QStringLiteral("计数所用的 YOLO ONNX 模型文件路径"));
    setParamTooltip(QStringLiteral("classNamesPath"),
                    QStringLiteral("类别名文件 classes.txt 路径，留空时取模型同目录下的同名文件"));
    setParamTooltip(QStringLiteral("inputSize"),
                    QStringLiteral("计数网络输入的正方形边长（像素）"));
    setParamTooltip(QStringLiteral("confThresh"),
                    QStringLiteral("计数检测框的置信度阈值"));
    setParamTooltip(QStringLiteral("nmsThresh"),
                    QStringLiteral("计数检测框的 NMS 重叠阈值"));
    setParamTooltip(QStringLiteral("lineA_x"),
                    QStringLiteral("计数线端点 A 的列坐标（像素）"));
    setParamTooltip(QStringLiteral("lineA_y"),
                    QStringLiteral("计数线端点 A 的行坐标（像素）"));
    setParamTooltip(QStringLiteral("lineB_x"),
                    QStringLiteral("计数线端点 B 的列坐标（像素）"));
    setParamTooltip(QStringLiteral("lineB_y"),
                    QStringLiteral("计数线端点 B 的行坐标（像素）"));
    setParamTooltip(QStringLiteral("direction"),
                    QStringLiteral("计数方向：0=双向；1=只计 A→B 侧；2=只计 B→A 侧"));
    setParamTooltip(QStringLiteral("minHits"),
                    QStringLiteral("目标连续被检测到多少帧才确认并参与计数"));
    setParamTooltip(QStringLiteral("maxMissed"),
                    QStringLiteral("允许目标连续漏检多少帧仍保持跟踪"));
    setParamTooltip(QStringLiteral("resetCounter"),
                    QStringLiteral("开启后下一次运行前清零累计计数"));
    setParamTooltip(QStringLiteral("scale"),
                    QStringLiteral("计数模型前处理的缩放系数"));
    setParamTooltip(QStringLiteral("swapRB"),
                    QStringLiteral("计数模型前处理是否交换 BGR 与 RGB"));
    setParamTooltip(QStringLiteral("mean"),
                    QStringLiteral("计数模型前处理的均值（R,G,B 逗号分隔）"));
    m_params[QStringLiteral("countNote")] = QString();
}

void ObjectCountingNode::resetCounting()
{
    QMutexLocker locker(&m_countingMutex);
    m_totalCount = 0;
    m_perClassCount.clear();
    m_tracker.reset();
    m_lineCounter = LineCounter();
    m_lastLineKey.clear();
    m_initedLine = false;
}

void ObjectCountingNode::onRoundStart()
{
    if (m_params.value(QStringLiteral("resetOnStart"), true).toBool())
        resetCounting();
}

void ObjectCountingNode::run(bool /*autoSwitch*/)
{
    // 整帧检测可能较慢，但锁只在本节点的计数状态生命周期内有效；不跨节点/流程。
    // 与 resetCounting() 同为递归锁，run 内的一次性清零不会自死锁。
    QMutexLocker locker(&m_countingMutex);
    m_params[QStringLiteral("lastError")] = QString();
    setParamDirect(QStringLiteral("moduleStatus"), false);
    m_outputImage.Clear();
    setOutputData(0, QSharedPointer<DataObject>());
    setOutputData(1, QSharedPointer<DataObject>());
    setOutputData(2, QSharedPointer<DataObject>());
    // AA2：失败帧的「本帧新增/在跟」必须归零，不能沿用上一帧；累计计数是跨帧语义，
    // 保留 m_totalCount 原值并通过 countNote 说明「本帧未完成」，避免把它误清成 0。
    m_params[QStringLiteral("addedThisFrame")] = 0;
    m_params[QStringLiteral("activeTracks")] = 0;
    m_params[QStringLiteral("countNote")] = QStringLiteral("本帧未完成计数，累计沿用上次");

    if (m_params.value(QStringLiteral("resetCounter")).toBool()) {
        resetCounting();
        setParamDirect(QStringLiteral("resetCounter"), false);
    }

    if (!m_inputImage.IsInitialized()) {
        m_params[QStringLiteral("lastError")] = QStringLiteral("没有输入图像");
        return;
    }
    const cv::Mat img = OpencvUtil::imageToMatView(m_inputImage);
    if (img.empty()) {
        m_params[QStringLiteral("lastError")] = QStringLiteral(
            "计数节点：输入图像不可用（为空、桥接失败或仅支持单通道/三通道图像）");
        return;
    }

    // 计数线变化才重建（参数面板改了就重建，避免用旧线计数）
    const QString lineKey = QStringLiteral("%1,%2,%3,%4")
                                .arg(m_params.value(QStringLiteral("lineA_x")).toInt())
                                .arg(m_params.value(QStringLiteral("lineA_y")).toInt())
                                .arg(m_params.value(QStringLiteral("lineB_x")).toInt())
                                .arg(m_params.value(QStringLiteral("lineB_y")).toInt());
    if (!m_initedLine || lineKey != m_lastLineKey) {
        const cv::Point2f a(float(m_params.value(QStringLiteral("lineA_x")).toInt()),
                            float(m_params.value(QStringLiteral("lineA_y")).toInt()));
        const cv::Point2f b(float(m_params.value(QStringLiteral("lineB_x")).toInt()),
                            float(m_params.value(QStringLiteral("lineB_y")).toInt()));
        m_lineCounter.setLine(a, b);
        m_lastLineKey = lineKey;
        m_initedLine = true;
    }
    if (!m_lineCounter.valid()) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("计数线长度为 0：请设置不同的 A/B 点");
        return;
    }

    const QString modelPath = ProjectPaths::resolveExecutionPath(
        m_params.value(QStringLiteral("modelPath")).toString()).trimmed();
    if (modelPath.isEmpty()) {
        m_params[QStringLiteral("lastError")] = QStringLiteral("未配置 YOLO 模型");
        return;
    }


    // ── 检测（复用 DnnDetectNode 的加载与解码，避免复制 YOLO 前处理）──
    QVector<DetectionBox> boxes;
    QString classWarn;   // 类别告警：留到累计摘要后面显示（P2-11）
    try {
        // 共享网络互斥（2026-10-29 复核 P2-14）：与检测节点同一把锁
        // 模型缓存（2026-10-30 r19 P1-9）：与检测节点共用同一份缓存——按模型分锁、
        // 后端只在加载时设、键含 mtime；锁只包 setInput/forward。
        const bool useOpenCL =
            m_params.value(QStringLiteral("dnnBackend"), 0).toInt() == 1;
        QString netErr;
        std::shared_ptr<DnnNetEntry> entry = DnnNetCache::acquire(modelPath, useOpenCL, &netErr);
        if (!entry || entry->net.empty()) {
            m_params[QStringLiteral("lastError")] =
                netErr.isEmpty() ? DnnNetCache::textLoadFailed() : netErr;
            return;
        }
        const int inputSize = m_params.value(QStringLiteral("inputSize"), 640).toInt();
        // 前处理与检测节点共用（2026-10-29 复核 P1-7）：先前直接拉伸进正方形，而
        // parseYoloOutput 是按 letterbox 反算的 ⇒ 非方图上的框位会偏，过线用的正是这个中心。
        const double scale = m_params.value(QStringLiteral("scale"), 1.0 / 255.0).toDouble();
        const bool swapRB = m_params.value(QStringLiteral("swapRB"), true).toBool();
        cv::Scalar mean(0, 0, 0);
        {
            const QStringList parts =
                m_params.value(QStringLiteral("mean"), QStringLiteral("0,0,0"))
                    .toString()
                    .split(QLatin1Char(','));
            if (parts.size() == 3)
                mean = cv::Scalar(parts[0].toDouble(), parts[1].toDouble(), parts[2].toDouble());
        }

        cv::Mat blob;
        if (!DnnDetectNode::yoloBlob(img, inputSize, scale, swapRB, mean, &blob)) {
            m_params[QStringLiteral("lastError")] = DnnDetectNode::msgYoloPreprocessFailed();
            return;
        }
        cv::Mat out;
        {
            QMutexLocker netLocker(&entry->mutex);   // 同模型串行、不同模型并发
            entry->net.setInput(blob);
            out = entry->net.forward();
        }

        const double conf = m_params.value(QStringLiteral("confThresh")).toDouble();
        const double nms = m_params.value(QStringLiteral("nmsThresh")).toDouble();
        const int layout = m_params.value(QStringLiteral("yoloLayout"), 0).toInt();
        if (!DnnDetectNode::parseYoloOutput(out, inputSize, cv::Size(img.cols, img.rows),
                                            conf, nms, boxes, layout)) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("检测输出无法解析（模型与输入尺寸不匹配？）");
            return;
        }
        // AA1：与 DnnDetect/DnnInfer/DnnSegment 同口径——方案保存时该路径被自动相对化，
        // 不锚定到方案目录时会按进程 cwd 解析失败，所有目标都变成「(未分类)」。
        const QString clsPath = ProjectPaths::resolveExecutionPath(
            m_params.value(QStringLiteral("classNamesPath")).toString()).trimmed();
        const QStringList classNames = DnnDetectNode::loadClassNames(modelPath, clsPath);
        for (auto &b : boxes)
            if (b.classId >= 0 && b.classId < classNames.size())
                b.className = classNames[b.classId];
        // 类别校验（2026-10-28）：classes.txt 缺失/行数不足是现场最高频的配置错，
        // 直接把"几个框没名字"说出来，比让人对着一张全是数字的图猜要快
        // 类别校验（2026-10-28，2026-10-29 复核 P2-11 修正）：两个数字原先都是
        // classNames.size()——模型类别数根本没参与；且这段在成功返回时被累计摘要覆盖。
        // 改成「框上最大 classId + 1」对「classes.txt 行数」，并把告警留到摘要后面。
        int unnamed = 0, maxClassId = -1;
        for (const auto &b : boxes) {
            if (b.classId > maxClassId)
                maxClassId = b.classId;
            if (b.className.isEmpty() && b.classId >= 0)
                ++unnamed;
        }
        if (unnamed > 0) {
            classWarn = QStringLiteral("模型输出 %1 类，classes.txt 只有 %2 行：%3 个框无类名")
                            .arg(maxClassId + 1)
                            .arg(classNames.size())
                            .arg(unnamed);
        }
    } catch (const cv::Exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("推理异常：%1").arg(QString::fromUtf8(e.what()));
        return;
    }

    // ── 跟踪 + 过线 ──
    ObjectTracker::Config cfg;
    cfg.minHits = m_params.value(QStringLiteral("minHits")).toInt();
    cfg.maxMissed = m_params.value(QStringLiteral("maxMissed")).toInt();
    // 只同步配置、**不清轨迹**（2026-10-28）：每帧重建跟踪器会把 ID 归零，
    // 同一个物体每次都被当新目标——那正是计数翻倍最常见的原因。
    m_tracker.setConfig(cfg);

    const QVector<ObjectTrack> tracks = m_tracker.update(boxes);
    const int dirMode = m_params.value(QStringLiteral("direction")).toInt();
    // 方向过滤交给计数器（2026-10-28 P2-2）：节点侧二次过滤会让"被过滤的穿越"仍写进
    // 已计集合，同一个 ID 后来再穿就永远不计了。
    const int allowedDir = (dirMode == 1) ? +1 : (dirMode == 2) ? -1 : 0;
    const QVector<LineCounter::Event> events =
        m_lineCounter.update(tracks, /*confirmedOnly=*/true,
                             [this](const ObjectTrack &t) { return m_tracker.confirmed(t); },
                             allowedDir);
    int added = 0;
    for (const LineCounter::Event &e : events) {
        ++m_totalCount;
        ++added;
        const QString cls = e.className.isEmpty() ? QStringLiteral("(未分类)") : e.className;
        m_perClassCount[cls] += 1;
    }

    // ── 输出 ──
    cv::Mat vis = img.clone();
    for (const ObjectTrack &t : tracks) {
        const cv::Rect r(cvRound(t.box.x), cvRound(t.box.y), cvRound(t.box.width),
                         cvRound(t.box.height));
        const bool conf = m_tracker.confirmed(t);
        cv::rectangle(vis, r, conf ? cv::Scalar(0, 220, 0) : cv::Scalar(0, 165, 255), 2);
        cv::putText(vis, cv::format("#%d %s", t.id, t.className.toStdString().c_str()),
                    cv::Point(r.x, std::max(12, r.y - 6)), cv::FONT_HERSHEY_SIMPLEX, 0.5,
                    conf ? cv::Scalar(0, 220, 0) : cv::Scalar(0, 165, 255), 1);
    }
    // 计数线 + 累计值
    cv::line(vis,
             cv::Point(m_params.value(QStringLiteral("lineA_x")).toInt(),
                       m_params.value(QStringLiteral("lineA_y")).toInt()),
             cv::Point(m_params.value(QStringLiteral("lineB_x")).toInt(),
                       m_params.value(QStringLiteral("lineB_y")).toInt()),
             cv::Scalar(255, 128, 0), 2);
    cv::putText(vis, cv::format("count=%d (+%d)", m_totalCount, added), cv::Point(8, 28),
                cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 255, 255), 2);

    m_outputImage = OpencvUtil::matToImage(vis);
    if (m_outputImage.IsInitialized()) {
        auto imgObj = QSharedPointer<DataObject>::create();
        imgObj->setImage(m_outputImage);
        setOutputData(0, imgObj);
    }

    auto cntObj = QSharedPointer<DataObject>::create();
    cntObj->setValue(double(m_totalCount));
    setOutputData(1, cntObj);

    QJsonObject root;
    root[QStringLiteral("total")] = m_totalCount;
    root[QStringLiteral("addedThisFrame")] = added;
    root[QStringLiteral("activeTracks")] = tracks.size();
    QJsonObject perClass;
    for (auto it = m_perClassCount.constBegin(); it != m_perClassCount.constEnd(); ++it)
        perClass[it.key()] = it.value();
    root[QStringLiteral("perClass")] = perClass;
    QJsonArray evArr;
    for (const LineCounter::Event &e : events) {
        QJsonObject o;
        o[QStringLiteral("id")] = e.trackId;
        o[QStringLiteral("class")] = e.className;
        o[QStringLiteral("dir")] = e.direction;
        evArr.append(o);
    }
    root[QStringLiteral("events")] = evArr;
    auto jsonObj = QSharedPointer<DataObject>::create();
    jsonObj->setType(DataObject::DataType::String);
    jsonObj->setData(QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
    setOutputData(2, jsonObj);

    QString note = QStringLiteral("累计 %1（本帧 +%2，在跟 %3）")
                       .arg(m_totalCount)
                       .arg(added)
                       .arg(tracks.size());
    if (!classWarn.isEmpty())
        note += QStringLiteral("\n") + classWarn;
    m_params[QStringLiteral("countNote")] = note;
    // VM「模块结果」展示用（结果字段）：累计计数/本帧新增/在跟目标数
    m_params[QStringLiteral("totalCount")] = m_totalCount;
    m_params[QStringLiteral("addedThisFrame")] = added;
    m_params[QStringLiteral("activeTracks")] = static_cast<int>(tracks.size());
    setParamDirect(QStringLiteral("moduleStatus"), true);
}

RoiShape ObjectCountingNode::geometryRoi() const
{
    RoiShape s;
    const int ax = m_params.value(QStringLiteral("lineA_x"), 0).toInt();
    const int ay = m_params.value(QStringLiteral("lineA_y"), 0).toInt();
    const int bx = m_params.value(QStringLiteral("lineB_x"), 0).toInt();
    const int by = m_params.value(QStringLiteral("lineB_y"), 0).toInt();
    // 两端重合 = 未设置/已清除：退化线本就无效，不在画布上画
    if (ax == bx && ay == by)
        return s;
    s.type = RoiType::Line;
    s.p1 = QPointF(ax, ay);
    s.p2 = QPointF(bx, by);
    return s;
}

void ObjectCountingNode::applyGeometryRoi(const RoiShape &shape)
{
    // 清除几何：四个坐标归零（几何回显与 run() 的退化线判红口径一致）
    if (shape.type == RoiType::None) {
        setParam(QStringLiteral("lineA_x"), 0);
        setParam(QStringLiteral("lineA_y"), 0);
        setParam(QStringLiteral("lineB_x"), 0);
        setParam(QStringLiteral("lineB_y"), 0);
        return;
    }
    if (shape.type != RoiType::Line)
        return;
    // setParam 会触发 triggerDelayedPreview()，无需额外接线即可刷新画布
    setParam(QStringLiteral("lineA_x"), qRound(shape.p1.x()));
    setParam(QStringLiteral("lineA_y"), qRound(shape.p1.y()));
    setParam(QStringLiteral("lineB_x"), qRound(shape.p2.x()));
    setParam(QStringLiteral("lineB_y"), qRound(shape.p2.y()));
}

QWidget *ObjectCountingNode::createParamPanel()
{
    return createAutoParamPanel();
}

void ObjectCountingNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> ObjectCountingNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 累计计数/本帧新增/在跟目标数。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("totalCount"), QStringLiteral("累计计数"),
                          QString(), 0)
           << resultValue(QStringLiteral("addedThisFrame"), QStringLiteral("本帧新增"),
                          QString(), 0)
           << resultValue(QStringLiteral("activeTracks"), QStringLiteral("在跟目标数"),
                          QString(), 0);
    return fields;
}
