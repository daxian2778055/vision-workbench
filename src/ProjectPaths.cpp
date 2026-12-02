#include "ProjectPaths.h"
#include "PathSafety.h"   // AG5：解析 junction/reparse 的真实落点，canonicalFilePath 不解析 junction

#include "HalconNode.h"
#include "MvsImageSourceNode.h"
#include "NodeBase.h"
#include "ParamSpec.h"
#include "FlowScene.h"

#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>

namespace ProjectPaths {

namespace {

QString s_currentSchemeFilePath;   // 进程级方案基目录快照位
QMutex g_schemePathMutex;          // AH8j：读写双方必须共用这一把锁

/// 目录内判定：cleanPath 后大小写不敏感的「同一目录或前缀成子路径」测试。
/// 头长度判断先行，杜绝前缀沾边（C:/plan !== C:/plan_other）与斜杠方向差。
bool sameOrInsideDir(const QString &candidateAbs, const QString &dirAbs)
{
    const QString c = QDir::cleanPath(candidateAbs);
    const QString d = QDir::cleanPath(dirAbs);
    if (d.isEmpty())
        return false;
    if (c.compare(d, Qt::CaseInsensitive) == 0)
        return true;
    QString prefix = d;
    if (!prefix.endsWith(QLatin1Char('/')))
        prefix += QLatin1Char('/');
    if (c.size() <= prefix.size())
        return false;
    return c.left(prefix.size()).compare(prefix, Qt::CaseInsensitive) == 0;
}

/// Resolve an existing path through reparse points, retaining any missing tail.
/// This lets path review catch a missing asset below an in-scheme junction too.
QString resolveFinalPathWithMissingTail(const QString &candidateAbs)
{
    QFileInfo current(QDir::cleanPath(candidateAbs));
    QString missingTail;
    while (!current.exists() && !current.isSymLink()) {
        const QString name = current.fileName();
        const QString parent = current.absolutePath();
        if (name.isEmpty()
            || QDir::cleanPath(parent).compare(QDir::cleanPath(current.absoluteFilePath()),
                                               Qt::CaseInsensitive) == 0) {
            return QString();
        }
        missingTail.prepend(QLatin1Char('/') + name);
        current.setFile(parent);
    }

    const QString realBase = resolveFinalPath(current.absoluteFilePath());
    if (realBase.isEmpty())
        return QString();
    return QDir::cleanPath(realBase + missingTail);
}

/// 遗传三节点（ImageReadNode / WriteFileNode / ToolboxOperatorNode）直接往参数表写
/// filePath，不经 makeFilePathParam 规格——审查面在此点名，规格 Array 覆盖形之外补一查。
const QLatin1String kLegacyFilePathKey("filePath");

}   // namespace

const char *pathScopeName(PathScope scope)
{
    switch (scope) {
    case PathScope::Empty: return "Empty";
    case PathScope::RelativeRaw: return "RelativeRaw";
    case PathScope::InSchemeDir: return "InSchemeDir";
    case PathScope::OutsideSchemeDir: return "OutsideSchemeDir";
    case PathScope::EscapedRelative: return "EscapedRelative";
    }
    return "Unknown";
}

QString schemeBaseDir(const QString &schemeFilePath)
{
    if (schemeFilePath.trimmed().isEmpty())
        return QDir::currentPath();
    // 方案文件自身路径为相对形态时也锚定 cwd（与解析同锚，不发明第二套语义）
    const QString dir = QFileInfo(schemeFilePath).absolutePath();
    return QFileInfo(dir).absoluteFilePath();
}

bool isInsideSchemeByCanonical(const QString &candidateAbs, const QString &schemeFilePath)
{
    QFileInfo fi(candidateAbs);
    // AG5：canonicalFilePath 在 Windows 不解析 junction（PathSafety.h 已实证），
    // 必须走 GetFinalPathNameByHandleW 那套解析真实落点，解析失败一律拒绝。
    const QString schemeReal = resolveFinalPath(schemeBaseDir(schemeFilePath));
    if (schemeReal.isEmpty())
        return false;
    // AG5c：目标文件已存在时校验文件本身——它自身可能是符号链接指向方案外，
    // 只解析父目录会放行。仅在目标不存在时回退到"父目录真实路径 + 文件名"。
    QString finalPath;
    if (fi.exists())
        finalPath = resolveFinalPath(candidateAbs);
    else {
        const QString parentReal = resolveFinalPath(fi.absolutePath());
        if (!parentReal.isEmpty())
            finalPath = QDir(parentReal).filePath(fi.fileName());
    }
    if (finalPath.isEmpty())
        return false;
    return sameOrInsideDir(finalPath, schemeReal);
}

PathScope classifySchemePath(const QString &raw, const QString &schemeFilePath)
{
    const QString v = raw.trimmed();
    if (v.isEmpty())
        return PathScope::Empty;
    if (QFileInfo(v).isRelative()) {
        // U-215（r11 复核 P1-1② 补形）：相对形态不再一律 RelativeRaw——先按方案目录锚定解析
        // （与 resolveSchemePath 同锚，未落盘方案回落 cwd），解析后仍在方案目录内的给
        // RelativeRaw；逃出去的（相对 `..` 形态）给 EscapedRelative，与目录外绝对路径同进
        // 确认闸——既有拍板口径「目录外未确认即拒载」在相对形态上同权执行。
        const QString resolved = resolveSchemePath(v, schemeFilePath);
        if (sameOrInsideDir(resolved, schemeBaseDir(schemeFilePath))) {
            const QString schemeReal = resolveFinalPathWithMissingTail(
                schemeBaseDir(schemeFilePath));
            const QString candidateReal = resolveFinalPathWithMissingTail(resolved);
            if (!schemeReal.isEmpty() && !candidateReal.isEmpty()
                && sameOrInsideDir(candidateReal, schemeReal)) {
                return PathScope::RelativeRaw;
            }
        }
        return PathScope::EscapedRelative;
    }
    if (sameOrInsideDir(v, schemeBaseDir(schemeFilePath))) {
        const QString schemeReal = resolveFinalPathWithMissingTail(
            schemeBaseDir(schemeFilePath));
        const QString candidateReal = resolveFinalPathWithMissingTail(v);
        if (!schemeReal.isEmpty() && !candidateReal.isEmpty()
            && sameOrInsideDir(candidateReal, schemeReal)) {
            return PathScope::InSchemeDir;
        }
    }
    return PathScope::OutsideSchemeDir;
}

QString resolveSchemePath(const QString &raw, const QString &schemeFilePath)
{
    const QString v = raw.trimmed();
    if (v.isEmpty())
        return QString();
    const QFileInfo fi(v);
    if (fi.isRelative())
        return QFileInfo(QDir(schemeBaseDir(schemeFilePath)), v).absoluteFilePath();
    return QDir::cleanPath(fi.absoluteFilePath());
}

void setCurrentSchemeFilePath(const QString &path)
{
    // AH8j：原实现两个访问器各持一把函数内静态 QMutex，读写从未真正互斥；
    // QString 隐式共享并发 detach/realloc 是 UB。统一用文件级唯一锁。
    QMutexLocker locker(&g_schemePathMutex);
    s_currentSchemeFilePath = path;
}

QString currentSchemeFilePath()
{
    QMutexLocker locker(&g_schemePathMutex);
    return s_currentSchemeFilePath;
}

QString resolveExecutionPath(const QString &raw)
{
    return resolveSchemePath(raw, currentSchemeFilePath());
}

QString makeSchemeRelativeIfInside(const QString &schemeFilePath, const QString &pickedAbsolute)
{
    if (schemeFilePath.trimmed().isEmpty())
        return pickedAbsolute;
    if (pickedAbsolute.trimmed().isEmpty())
        return pickedAbsolute;
    const QFileInfo fi(pickedAbsolute);
    if (!fi.isAbsolute())
        return pickedAbsolute;
    if (classifySchemePath(pickedAbsolute, schemeFilePath) != PathScope::InSchemeDir)
        return pickedAbsolute;
    const QString rel = QFileInfo(schemeFilePath).dir().relativeFilePath(pickedAbsolute);
    return rel.isEmpty() ? pickedAbsolute : rel;
}

static void tallyHit(PathReview &review, const QString &nodeName, const QString &paramName,
                     const QString &raw, PathScope scope)
{
    PathReviewHit hit;
    hit.nodeName = nodeName;
    hit.paramName = paramName;
    hit.rawPath = raw;
    hit.scope = scope;
    if (scope == PathScope::OutsideSchemeDir) {
        ++review.outsideCount;
        review.outsideHits.append(hit);
    } else if (scope == PathScope::RelativeRaw) {
        ++review.relativeCount;
        review.relativeHits.append(hit);
    } else if (scope == PathScope::EscapedRelative) {
        // U-215：相对逃逸单独计数与点名——提示面文字各格保持准确（「绝对」措辞不混装）。
        ++review.escapedRelativeCount;
        review.escapedRelativeHits.append(hit);
    }
}

PathReview reviewScenes(const QList<FlowScene *> &scenes, const QString &schemeFilePath)
{
    PathReview review;
    for (FlowScene *scene : scenes) {
        if (!scene)
            continue;
        const QList<NodeBase *> nodes = scene->nodes();
        for (NodeBase *nb : nodes) {
            if (!nb)
                continue;
            auto *hn = qobject_cast<HalconNode *>(nb);
            if (!hn)
                continue;
            QStringList covered;
            const ParamSpecList specs = hn->paramSpecs();
            for (const ParamSpec &spec : specs) {
                if (spec.type != ParamType::FilePath)
                    continue;
                covered.append(spec.name);
                const QString raw = hn->getParam(spec.name).toString().trimmed();
                if (raw.isEmpty())
                    continue;
                tallyHit(review, hn->name(), spec.name, raw,
                         classifySchemePath(raw, schemeFilePath));
            }
            /// MVS 图像源的目录快照位是成员不是参数表条目（序列化键同名 filePath），单独点名。
            if (auto *mvs = qobject_cast<MvsImageSourceNode *>(nb)) {
                const QString raw = mvs->getFilePath().trimmed();
                if (!raw.isEmpty())
                    tallyHit(review, hn->name(), kLegacyFilePathKey, raw,
                             classifySchemePath(raw, schemeFilePath));
                // AG4b：多图清单是独立的持久化路径集合，执行时会逐张读取；
                // filePath 为空时也必须逐项审查，否则项目外图像可绕过路径确认进入流程。
                for (const QString &img : mvs->localImageFiles()) {
                    const QString one = img.trimmed();
                    if (one.isEmpty())
                        continue;
                    tallyHit(review, hn->name(), QStringLiteral("localImageFiles"), one,
                             classifySchemePath(one, schemeFilePath));
                }
                // P10：MVS 的 getParam("filePath") 与 getFilePath() 同源，
                // 不计入 covered 会让下面的遗传键补查把同一路径算第二遍
                covered.append(QString(kLegacyFilePathKey));
            }
            /// 遗传三键：无规格覆盖时补查 filePath。
            if (!covered.contains(QString(kLegacyFilePathKey))) {
                const QString raw = hn->getParam(kLegacyFilePathKey).toString().trimmed();
                if (!raw.isEmpty())
                    tallyHit(review, hn->name(), kLegacyFilePathKey, raw,
                             classifySchemePath(raw, schemeFilePath));
            }
        }
    }
    return review;
}

QString pathReviewSummary(const PathReview &review)
{
    if (review.outsideHits.isEmpty() && review.escapedRelativeHits.isEmpty()
        && review.relativeCount == 0)
        return QString();
    QStringList parts;
    if (!review.outsideHits.isEmpty()) {
        parts << QStringLiteral("方案目录外绝对路径 %1 处").arg(review.outsideCount);
    }
    if (!review.escapedRelativeHits.isEmpty()) {
        // U-215：相对逃逸单独一格——文字各格准确（这些不是绝对路径，是解析后落出方案的相对形态）。
        parts << QStringLiteral("相对逃逸 %1 处（解析后落出方案目录，须与目录外绝对路径同确认）")
                     .arg(review.escapedRelativeCount);
    }
    if (review.relativeCount > 0) {
        parts << QStringLiteral("相对路径 %1 处（执行时按方案目录解析）").arg(review.relativeCount);
    }
    return parts.join(QStringLiteral("；"));
}

}   // namespace ProjectPaths
