#include "OutputImageNode.h"
#include "OpencvUtil.h"
#include "ProjectPaths.h"
#include "LargeFileImageStore.h"
#include "DataObject.h"
#include "FlowScene.h"
#include "Connection.h"
#include "Port.h"
#include "NodeOverlayCollector.h"
#include "OverlayRenderer.h"

#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QPushButton>
#include <QLineEdit>
#include <QVBoxLayout>
#include <QFileDialog>
#include <QSignalBlocker>

#include "ImageFileIO.h"
#include "ImageSaveQueue.h"
#include "SavedImageLedger.h"

#include <QStorageInfo>

#include <cmath>

namespace {

enum SaveCondition { SaveAll = 0, SaveWhenOk = 1, SaveWhenNg = 2, SaveNever = 3 };
enum StorageMode { StopWhenFull = 0, OverwriteOldest = 1 };

constexpr double kBytesPerGb = 1024.0 * 1024.0 * 1024.0;
constexpr int kReclaimPerSave = 50;   ///< 覆盖存储时每次存图最多删几张，避免一轮卡在清理上

/// 触发变量文本 → "OK" / "NG"；认不出返回空串。
QString verdictFromText(const QString &raw)
{
    const QString text = raw.trimmed().toLower();
    if (text == QLatin1String("ok") || text == QLatin1String("true"))
        return QStringLiteral("OK");
    if (text == QLatin1String("ng") || text == QLatin1String("false"))
        return QStringLiteral("NG");
    bool isNumber = false;
    const double value = text.toDouble(&isNumber);
    if (!isNumber || !std::isfinite(value))
        return QString();
    return value != 0.0 ? QStringLiteral("OK") : QStringLiteral("NG");
}

} // namespace

OutputImageNode::OutputImageNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("输出图像"));
    m_type = IMAGE_ACQUISITION;
}

void OutputImageNode::init()
{
    HalconNode::init();
    const auto grouped = [](ParamSpec spec, const QString &group) {
        spec.group = group;
        return spec;
    };
    const QString triggerGroup = QStringLiteral("存图条件");
    const QString storageGroup = QStringLiteral("存储管理");
    const QString renderGroup = QStringLiteral("渲染图");
    registerParams({
        makeBoolParam(QStringLiteral("saveEnable"), true, QStringLiteral("存图使能")),
        makeFilePathParam(QStringLiteral("saveDir"), QStringLiteral("captures"),
                          QStringLiteral("保存目录（空=方案目录）")),
        makeStringParam(QStringLiteral("namePattern"),
                        QStringLiteral("IMG_%yyyyMMdd%_%HHmmss%_%f_%n"),
                        QStringLiteral("命名规则")),
        makeEnumParam(QStringLiteral("format"), 0,
                      { QStringLiteral("png"), QStringLiteral("bmp"), QStringLiteral("jpg"),
                        QStringLiteral("tif") },
                      QStringLiteral("图片格式")),
        makeIntParam(QStringLiteral("jpegQuality"), 95, 1, 100,
                     QStringLiteral("图片压缩质量（仅 jpg）")),
        makeBoolParam(QStringLiteral("overwrite"), false, QStringLiteral("同名覆盖（关=自动加序号）")),
        makeBoolParam(QStringLiteral("dateDir"), false, QStringLiteral("生成日期目录")),
        grouped(makeBoolParam(QStringLiteral("triggerSave"), false, QStringLiteral("触发保存")),
                triggerGroup),
        grouped(makeStringParam(QStringLiteral("triggerVar"), QString(),
                                QStringLiteral("触发变量")), triggerGroup),
        grouped(makeEnumParam(QStringLiteral("saveCondition"), SaveAll,
                              { QStringLiteral("全部保存"), QStringLiteral("OK时保存"),
                                QStringLiteral("NG时保存"), QStringLiteral("不保存") },
                              QStringLiteral("保存条件")), triggerGroup),
        grouped(makeIntParam(QStringLiteral("saveInterval"), 1, 1, 10,
                             QStringLiteral("存图间隔（触发存图时缓存的图像张数）")), triggerGroup),
        grouped(makeBoolParam(QStringLiteral("saveRendered"), false,
                              QStringLiteral("保存渲染图（叠加结果图元，与界面一致）")), renderGroup),
        grouped(makeEnumParam(QStringLiteral("storageMode"), StopWhenFull,
                              { QStringLiteral("停止存储"), QStringLiteral("覆盖存储") },
                              QStringLiteral("存储方式")), storageGroup),
        grouped(makeDoubleParam(QStringLiteral("minFreeGB"), 1.0, 0.0, 100000.0,
                                QStringLiteral("磁盘剩余空间"), QStringLiteral("GB")),
                storageGroup),
        grouped(makeIntParam(QStringLiteral("maxSaveDays"), 0, 0, 500,
                             QStringLiteral("最大保存天数"), QStringLiteral("天")), storageGroup),
        grouped(makeBoolParam(QStringLiteral("syncSave"), false,
                              QStringLiteral("同步保存（本轮确认写完）")), storageGroup),
        grouped(makeIntParam(QStringLiteral("queueWaitMs"), 500, 0, 60000,
                             QStringLiteral("队列满等待"), QStringLiteral("ms")), storageGroup),
    });
    setParamTooltip(QStringLiteral("saveEnable"),
                    QStringLiteral("关闭后只把图像传给下游，不写盘"));
    setParamTooltip(QStringLiteral("saveDir"),
                    QStringLiteral("存图目录；留空时写到当前方案所在目录，相对路径按方案目录解析"));
    setParamTooltip(QStringLiteral("format"),
                    QStringLiteral("保存图片的编码格式；jpg 受「图片压缩质量」影响，png/bmp/tif 无损"));
    setParamTooltip(QStringLiteral("jpegQuality"),
                    QStringLiteral("仅 jpg 生效：1~100，数值越大画质越好、文件越大"));
    setParamTooltip(QStringLiteral("overwrite"),
                    QStringLiteral("开启后同名文件直接覆盖；关闭时自动追加序号，不覆盖已有图片"));
    setParamTooltip(QStringLiteral("triggerSave"),
                    QStringLiteral("开启后由「触发变量」决定是否存图，并受「保存条件」与「存图间隔」约束"));
    setParamTooltip(QStringLiteral("dateDir"),
                    QStringLiteral("按月份和日期建子目录，如 202612/20261227"));
    setParamTooltip(QStringLiteral("triggerVar"),
                    QStringLiteral("一般引用「条件判断」的 conditionResult，如 {3.conditionResult}。"
                                   "true/非零/OK 为 OK，false/0/NG 为 NG。"
                                   "若引用的模块自身会判 NG，而所在流程开着「判 NG/失败时停止流程」，"
                                   "流程会在该模块停下，执行不到存图；在流程标签右键菜单关掉即可（新建流程默认已关）"));
    setParamTooltip(QStringLiteral("saveCondition"),
                    QStringLiteral("仅在开启「触发保存」后生效；OK/NG 图分别存到 OK、NG 子目录"));
    setParamTooltip(QStringLiteral("storageMode"),
                    QStringLiteral("剩余空间不足时：停止存储=本模块判红并说明原因；"
                                   "覆盖存储=先删最旧的存图。只删本模块存过且未被改动的图片"));
    setParamTooltip(QStringLiteral("minFreeGB"),
                    QStringLiteral("存图磁盘至少保留的空间，0 表示不检查"));
    setParamTooltip(QStringLiteral("maxSaveDays"),
                    QStringLiteral("超过天数的存图自动删除，0 表示不按天数删除"));
    setParamTooltip(QStringLiteral("namePattern"),
                    QStringLiteral("可用占位：%yyyyMMdd%、%HHmmss%、%f（帧号）、%n"));
    setParamTooltip(QStringLiteral("syncSave"),
                    QStringLiteral("默认关闭：图像进入后台存图队列即算成功，编码与写盘在后台完成；"
                                   "写盘失败会报警并记到对应轮次。开启后在本轮内写完，写失败本轮判红"));
    setParamTooltip(QStringLiteral("queueWaitMs"),
                    QStringLiteral("后台存图队列满时最多等待多久；仍满则本轮存图判红并写原因"));
    setParamTooltip(QStringLiteral("saveInterval"),
                    QStringLiteral("仅在开启「触发保存」时生效：缓存最近 N 帧（1~10），触发条件满足时"
                                   "把缓存帧一起存盘并清空缓存；1 表示只存当前帧"));
    setParamTooltip(QStringLiteral("saveRendered"),
                    QStringLiteral("开启后保存叠加了结果图元（测量线/圆/点/标注、文本显示）的渲染图，"
                                   "叠加内容与界面图像显示一致；关闭时保存原图。传给下游的仍是原图"));
}

bool OutputImageNode::evaluateSaveTrigger(bool *shouldSave, QString *verdict, QString *error) const
{
    *shouldSave = m_params.value(QStringLiteral("saveEnable"), true).toBool();
    verdict->clear();
    if (!*shouldSave || !m_params.value(QStringLiteral("triggerSave"), false).toBool())
        return true;

    const int condition = m_params.value(QStringLiteral("saveCondition"), SaveAll).toInt();
    if (condition == SaveNever) {
        *shouldSave = false;
        return true;
    }
    const QString raw = m_params.value(QStringLiteral("triggerVar")).toString().trimmed();
    if (raw.isEmpty()) {
        if (condition == SaveAll)
            return true;
        *error = QStringLiteral("已开启触发保存，但没有设置触发变量");
        return false;
    }
    *verdict = verdictFromText(raw);
    if (verdict->isEmpty()) {
        *error = QStringLiteral("触发变量的值无法判断 OK/NG：%1").arg(raw);
        return false;
    }
    if (condition == SaveWhenOk)
        *shouldSave = *verdict == QLatin1String("OK");
    else if (condition == SaveWhenNg)
        *shouldSave = *verdict == QLatin1String("NG");
    return true;
}

bool OutputImageNode::ensureFreeSpace(const QString &root, QString *error) const
{
    const double minFreeGb = m_params.value(QStringLiteral("minFreeGB"), 1.0).toDouble();
    if (minFreeGb <= 0.0)
        return true;
    QStorageInfo storage(root);
    if (!storage.isValid() || !storage.isReady() || storage.bytesTotal() <= 0) {
        *error = QStringLiteral("无法读取存图磁盘的剩余空间：%1").arg(root);
        return false;
    }
    const double required = minFreeGb * kBytesPerGb;
    // 设定值比整块盘还大时永远满足不了：直接报错，不能为此把历史存图删光
    if (required >= double(storage.bytesTotal())) {
        *error = QStringLiteral("「磁盘剩余空间」设为 %1 GB，超过了磁盘总容量").arg(minFreeGb);
        return false;
    }
    const auto enough = [&storage, required]() {
        storage.refresh();
        return double(storage.bytesAvailable()) >= required;
    };
    if (enough())
        return true;
    int removed = 0;
    if (m_params.value(QStringLiteral("storageMode"), StopWhenFull).toInt() == OverwriteOldest) {
        removed = SavedImageLedger::reclaim(root, enough, kReclaimPerSave);
        if (enough())
            return true;
    }
    *error = QStringLiteral("磁盘剩余 %1 GB，低于设定的 %2 GB，本轮未存图（已清理旧图 %3 张）")
                 .arg(double(storage.bytesAvailable()) / kBytesPerGb, 0, 'f', 2)
                 .arg(minFreeGb).arg(removed);
    return false;
}

QString OutputImageNode::nextFreePath(const QString &key,
                                      const std::function<QString(int)> &nameForSeq) const
{
    constexpr int kMaxSeq = 99999;
    if (m_seqKey != key) {
        m_seqKey = key;
        m_seqHint = 1;
    }
    // 先从上次的位置往后找；到头后再从 1 找一遍（前面的可能已被清理掉）
    const int start = m_seqHint;
    for (int step = 0; step < kMaxSeq; ++step) {
        const int seq = (start - 1 + step) % kMaxSeq + 1;
        const QString candidate = nameForSeq(seq);
        // WS-19：异步存图时文件尚未落盘，排队中的路径同样算已占用，避免两轮选到同名。
        if (!QFileInfo::exists(candidate) && !ImageSaveQueue::instance()->isPending(candidate)) {
            m_seqHint = seq;
            return candidate;
        }
    }
    return QString();
}

QString OutputImageNode::resolveSavePath(QString *error, const QString &verdict) const
{
    return resolveSavePathFor(m_inputImage, error, verdict);
}

QString OutputImageNode::resolveSavePathFor(const ImageFrame &frame, QString *error,
                                            const QString &verdict) const
{
    const QString dirRaw = m_params.value(QStringLiteral("saveDir")).toString().trimmed();
    QString dir = ProjectPaths::resolveExecutionPath(dirRaw);
    if (dir.isEmpty()) {
        if (error) *error = QStringLiteral("保存目录为空");
        return QString();
    }
    QString name = m_params.value(QStringLiteral("namePattern")).toString().trimmed();
    if (name.isEmpty()) {
        if (error) *error = QStringLiteral("命名规则为空");
        return QString();
    }
    const QDateTime now = QDateTime::currentDateTime();
    if (!verdict.isEmpty()) {
        dir = QDir(dir).filePath(verdict);
        name += QLatin1Char('_') + verdict;
    }
    if (m_params.value(QStringLiteral("dateDir"), false).toBool())
        dir = QDir(dir).filePath(now.toString(QStringLiteral("yyyyMM/yyyyMMdd")));
    name.replace(QStringLiteral("%yyyyMMdd%"), now.toString(QStringLiteral("yyyyMMdd")));
    name.replace(QStringLiteral("%HHmmss%"), now.toString(QStringLiteral("HHmmss")));
    // WS-21：帧号从图像帧信息取（相机帧号/本地图源文件序号；未知为 0），存图文件名可回查帧号。
    name.replace(QStringLiteral("%f"), QString::number(frame.frameNumber()));
    // 清掉路径分隔符与非法字符，避免命名规则越出保存目录
    name.remove(QLatin1Char('/'));
    name.remove(QLatin1Char('\\'));
    const int fmtIdx = m_params.value(QStringLiteral("format"), 0).toInt();
    static const char *kExt[] = { ".png", ".bmp", ".jpg", ".tif" };
    const QString ext = QString::fromLatin1(kExt[fmtIdx >= 0 && fmtIdx < 4 ? fmtIdx : 0]);
    if (name.endsWith(ext, Qt::CaseInsensitive))
        name.chop(ext.size());

    const auto padded = [](int seq) {
        return QString::number(seq).rightJustified(3, QLatin1Char('0'));
    };
    const QDir target(dir);
    // P10 复核：%n 此前从未展开，默认命名规则会写出带字面量 %n 的文件名。
    // 有 %n 时展开为从 001 起的空闲序号，名字已唯一，不再追加 _001（避免双重序号）。
    if (name.contains(QStringLiteral("%n"))) {
        const QString path = nextFreePath(target.filePath(name + ext), [&](int seq) {
            return target.filePath(QString(name).replace(QStringLiteral("%n"), padded(seq)) + ext);
        });
        if (path.isEmpty() && error)
            *error = ImageFileIO::nameSequenceExhaustedReason();
        return path;
    }
    if (m_params.value(QStringLiteral("overwrite"), false).toBool())
        return target.filePath(name + ext);
    // P2 复核：序号用尽必须判红返回，不能停在最后一个已存在路径上静默覆盖。
    const QString path = nextFreePath(target.filePath(name + ext), [&](int seq) {
        return target.filePath(name + QLatin1Char('_') + padded(seq) + ext);
    });
    if (path.isEmpty() && error)
        *error = QStringLiteral("自动序号已用尽（1~99999 均被占用），未覆盖已有文件");
    return path;
}
QString OutputImageNode::lastSavedImagePath() const
{
    const QString path = m_params.value(QStringLiteral("lastSavedPath")).toString();
    if (path.isEmpty() || path == QStringLiteral("（待写入批次）"))
        return QString();
    return path;
}

NodeBase *OutputImageNode::upstreamSourceNode() const
{
    FlowScene *scene = flowSceneRef();
    if (!scene)
        return nullptr;
    const QList<Port *> ports = inputPorts();
    if (ports.isEmpty() || !ports.first())
        return nullptr;
    Port *inPort = ports.first();
    for (MyProject::Connection *conn : scene->connections()) {
        if (conn && conn->targetPort() == inPort)
            return conn->getSourceNode();
    }
    return nullptr;
}

ImageFrame OutputImageNode::frameForSave(const ImageFrame &frame) const
{
    if (!m_params.value(QStringLiteral("saveRendered"), false).toBool())
        return frame;
    NodeBase *source = upstreamSourceNode();
    QVector<OverlayShape> shapes;
    if (source) {
        // 与界面同一份结果图元收集（ImageDisplayController::collectOverlayFromNode 同实现）；
        // 执行线程里拿不到界面缓存的 vars 快照，用上游节点自己的公共结果字段补 elapsedMs。
        const QVariantMap vars = source->commonResultFields(source->lastElapsedMs());
        shapes = collectNodeOverlay(source, vars);
    }
    ImageFrame rendered = OverlayRenderer::renderFrame(frame, shapes);
    if (!rendered.IsInitialized())
        return ImageFrame();
    return rendered;
}

bool OutputImageNode::saveFrames(const QVector<ImageFrame> &frames, const QString &verdict,
                                 QString *error, QString *note, QString *lastPath)
{
    if (frames.isEmpty()) {
        *error = QStringLiteral("没有待保存的图像");
        return false;
    }
    // 大文件存图策略：开启后忽略本节点路径，攒批写 .dat（与 WriteFileNode 同口径）
    if (LargeFileImageStore *store = LargeFileImageStore::instance(); store->enabled()) {
        QString batch;
        QString why;
        for (int i = 0; i < frames.size(); ++i) {
            cv::Mat src = OpencvUtil::imageToMatView(frames.at(i));
            if (src.empty()) {
                *error = QStringLiteral("输入图像为空");
                return false;
            }
            QString entryName = verdict.isEmpty()
                ? fullName() : fullName() + QLatin1Char('_') + verdict;
            if (frames.size() > 1)
                entryName += QStringLiteral("_%1").arg(i + 1);
            if (!store->append(src, entryName, &batch, &why)) {
                *error = LargeFileImageStore::failureMessage(why);
                return false;
            }
        }
        *lastPath = batch.isEmpty() ? QStringLiteral("（待写入批次）") : batch;
        return true;
    }

    const QString root = ProjectPaths::resolveExecutionPath(
        m_params.value(QStringLiteral("saveDir")).toString().trimmed());
    const int maxSaveDays = m_params.value(QStringLiteral("maxSaveDays"), 0).toInt();
    // 先查空间再建本轮子目录：覆盖存储清旧图时会收掉空的日期目录
    const bool rootReady = QDir().mkpath(root);
    if (rootReady && !ensureFreeSpace(root, error)) {
        // 过期图必须照清，否则盘满后存图不成功、清理也永远轮不到
        SavedImageLedger::schedulePurge(root, maxSaveDays);
        return false;
    }
    const bool syncSave = m_params.value(QStringLiteral("syncSave"), false).toBool();
    const int waitMs = qBound(0, m_params.value(QStringLiteral("queueWaitMs"), 500).toInt(), 60000);
    QStringList savedPaths;
    for (const ImageFrame &frame : frames) {
        QString why;
        const QString path = resolveSavePathFor(frame, &why, verdict);
        if (path.isEmpty()) {
            *error = why;
            return false;
        }
        if (!rootReady || !QDir().mkpath(QFileInfo(path).absolutePath())) {
            *error = QStringLiteral("无法创建保存目录");
            return false;
        }
        std::vector<int> encodeParams;
        if (path.endsWith(QStringLiteral(".jpg"), Qt::CaseInsensitive))
            encodeParams = { cv::IMWRITE_JPEG_QUALITY,
                             m_params.value(QStringLiteral("jpegQuality"), 95).toInt() };
        // WS-19：默认异步存图——编码与写盘交给后台队列，检测线程只入队；
        // 勾选「同步保存」时保持旧行为（本轮确认写完，写失败本轮判红）。
        if (!syncSave) {
            ImageSaveQueue::Job job;
            job.path = path;
            job.root = root;
            job.nodeName = fullName();
            job.maxSaveDays = maxSaveDays;
            job.encodeParams = encodeParams;
            job.image = frame;
            if (auto ctx = ownerContext()) {
                const FlowRunContext::RoundIdentity identity = ctx->roundIdentity();
                job.runId = identity.runId;
                job.roundId = identity.roundId;
                job.flowName = ctx->flowName();
            }
            QString enqueueError;
            if (!ImageSaveQueue::instance()->enqueue(std::move(job), waitMs, &enqueueError)) {
                *error = enqueueError;
                return false;
            }
            savedPaths.append(path);
            continue;
        }
        cv::Mat src = OpencvUtil::imageToMatView(frame);
        if (src.empty()) {
            *error = QStringLiteral("输入图像为空");
            return false;
        }
        if (!ImageFileIO::write(path, src, &why, encodeParams)) {
            *error = QStringLiteral("图像写入失败：%1（%2）").arg(path, why);
            return false;
        }
        if (!SavedImageLedger::record(root, path))
            *note = QStringLiteral("图片已保存，但登记失败，不会被自动清理");
        savedPaths.append(path);
    }
    if (syncSave)
        SavedImageLedger::schedulePurge(root, maxSaveDays);
    *lastPath = savedPaths.last();
    if (!syncSave)
        *note = savedPaths.size() > 1
            ? QStringLiteral("已进入存图队列（%1 张）").arg(savedPaths.size())
            : QStringLiteral("已进入存图队列");
    else if (savedPaths.size() > 1 && note->isEmpty())
        *note = QStringLiteral("已保存 %1 张（含缓存帧）").arg(savedPaths.size());
    return true;
}

void OutputImageNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);
    m_recentFrames.clear();
    m_cacheRendered = false;
}

void OutputImageNode::run(bool /*autoSwitch*/)
{
    m_params[QStringLiteral("moduleStatus")] = false;
    invalidateRoundReasonFields();
    m_params[QStringLiteral("lastError")] = QString();
    m_params[QStringLiteral("lastSavedPath")] = QString();
    // 直接 run() 不走基类清场：先清上一轮输出端口，失败轮不得残留上一张图。
    clearAllOutputData();
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("没有输入图像");
            m_outputImage.Clear();
            return;
        }
        // 与 OpencvUtil::imageToMat 同口径的通道检查（不复制像素）：2 通道/4 通道以上判红。
        const cv::Mat &inputMat = m_inputImage.mat();
        if (inputMat.empty() || (inputMat.channels() != 1 && inputMat.channels() != 3)) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("输入图像为空");
            m_outputImage.Clear();
            return;
        }

        QString why;
        QString verdict;
        bool shouldSave = true;
        if (!evaluateSaveTrigger(&shouldSave, &verdict, &why)) {
            m_params[QStringLiteral("lastError")] = why;
            m_outputImage.Clear();
            return;
        }

        // WS-17 存图间隔：触发保存开启且间隔 > 1 时，缓存最近 N 帧（VM 4.4：触发存图时缓存的
        // 图像张数，最多 10 张）；触发条件满足时把缓存帧一起存盘并清空缓存，避免重复保存。
        const bool saveEnable = m_params.value(QStringLiteral("saveEnable"), true).toBool();
        const bool triggerSave = m_params.value(QStringLiteral("triggerSave"), false).toBool();
        const int saveInterval = qBound(1, m_params.value(QStringLiteral("saveInterval"), 1).toInt(), 10);
        const bool cacheMode = saveEnable && triggerSave && saveInterval > 1;
        QVector<ImageFrame> framesToSave;
        if (cacheMode) {
            const bool saveRendered = m_params.value(QStringLiteral("saveRendered"), false).toBool();
            if (m_cacheRendered != saveRendered) {
                m_recentFrames.clear();
                m_cacheRendered = saveRendered;
            }
            const ImageFrame cached = frameForSave(m_inputImage);
            if (!cached.IsInitialized()) {
                m_params[QStringLiteral("lastError")] = QStringLiteral("渲染图生成失败");
                m_outputImage.Clear();
                return;
            }
            m_recentFrames.append(cached);
            while (m_recentFrames.size() > saveInterval)
                m_recentFrames.removeFirst();
            if (!shouldSave) {
                m_params[QStringLiteral("saveNote")] =
                    verdict.isEmpty()
                        ? QStringLiteral("按设置不存图（已缓存 %1 张）").arg(m_recentFrames.size())
                        : QStringLiteral("本轮为 %1，不满足保存条件，未存图（已缓存 %2 张）")
                              .arg(verdict).arg(m_recentFrames.size());
                // 存图使能开着、只是本轮被条件过滤时，过期图仍要按天数清理（有每小时节流），
                // 否则「OK时保存」但一直 NG 时旧图永远不会被删。
                const QString root = ProjectPaths::resolveExecutionPath(
                    m_params.value(QStringLiteral("saveDir")).toString().trimmed());
                if (!root.isEmpty())
                    SavedImageLedger::schedulePurge(
                        root, m_params.value(QStringLiteral("maxSaveDays"), 0).toInt());
                m_params[QStringLiteral("moduleStatus")] = true;
                m_outputImage = m_inputImage;
                return;
            }
            framesToSave = m_recentFrames;
            m_recentFrames.clear();
        } else {
            if (!shouldSave) {
                // 不存图也是正常结果：图像照常传给下游，并说明本轮为什么没有文件
                m_params[QStringLiteral("saveNote")] = verdict.isEmpty()
                    ? QStringLiteral("按设置不存图")
                    : QStringLiteral("本轮为 %1，不满足保存条件，未存图").arg(verdict);
                // 存图使能开着、只是本轮被条件过滤时，过期图仍要按天数清理（有每小时节流），
                // 否则「OK时保存」但一直 NG 时旧图永远不会被删。
                if (saveEnable) {
                    const QString root = ProjectPaths::resolveExecutionPath(
                        m_params.value(QStringLiteral("saveDir")).toString().trimmed());
                    if (!root.isEmpty())
                        SavedImageLedger::schedulePurge(
                            root, m_params.value(QStringLiteral("maxSaveDays"), 0).toInt());
                }
                m_params[QStringLiteral("moduleStatus")] = true;
                m_outputImage = m_inputImage;
                return;
            }
            const ImageFrame frame = frameForSave(m_inputImage);
            if (!frame.IsInitialized()) {
                m_params[QStringLiteral("lastError")] = QStringLiteral("渲染图生成失败");
                m_outputImage.Clear();
                return;
            }
            framesToSave.append(frame);
        }

        QString note;
        QString lastPath;
        if (!saveFrames(framesToSave, verdict, &why, &note, &lastPath)) {
            m_params[QStringLiteral("lastError")] = why;
            m_outputImage.Clear();
            return;
        }
        if (!note.isEmpty())
            m_params[QStringLiteral("saveNote")] = note;
        m_params[QStringLiteral("lastSavedPath")] = lastPath;
        m_params[QStringLiteral("moduleStatus")] = true;
        m_outputImage = m_inputImage;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] = QString::fromLocal8Bit(e.what());
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = QStringLiteral("未知异常");
        m_outputImage.Clear();
    }
}

QWidget *OutputImageNode::createParamPanel()
{
    QWidget *panel = createAutoParamPanel();
    auto *btn = new QPushButton(QStringLiteral("选择保存目录…"));
    btn->setObjectName(QStringLiteral("outputImageChooseDir"));
    connect(btn, &QPushButton::clicked, this, [this, panel]() {
        QLineEdit *edit = panel->findChild<QLineEdit *>(QStringLiteral("saveDir"));
        const QString cur = edit ? edit->text()
                                 : m_params.value(QStringLiteral("saveDir")).toString();
        const QString dir = QFileDialog::getExistingDirectory(
            nullptr, QStringLiteral("选择保存目录"), cur);
        if (dir.isEmpty())
            return;
        const QString rel = ProjectPaths::makeSchemeRelativeIfInside(
            ProjectPaths::currentSchemeFilePath(), dir);
        if (edit) {
            QSignalBlocker b(edit);
            edit->setText(rel);
        }
        setParam(QStringLiteral("saveDir"), rel);
    });
    if (auto *lay = qobject_cast<QVBoxLayout *>(panel->layout()))
        lay->addWidget(btn);
    return panel;
}

void OutputImageNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}
