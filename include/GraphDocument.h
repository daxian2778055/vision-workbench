#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QSizeF>
#include <QString>
#include <QUuid>
#include <QSet>
#include <QVector>
#include <QRegularExpression>
#include <functional>
#include <algorithm>

/// OP-011：纯 QtCore 的图文档与稳定 ID。不依赖 QObject / QWidget / NodeBase / FlowScene，
/// 可在无界面进程里构造、修改、序列化与校验。场景只是它的编辑投影，执行链仍走既有投影。
namespace vfp::domain {

using NodeUid = QString;
using EdgeUid = QString;

struct GraphNode {
    NodeUid uid;
    int moduleId = 0;             // 旧模块号：显示与旧引用键，原样保留
    QString typeId;               // 注册表类型 ID，稳定类型身份
    int legacyNodeType = -1;
    QString name;
    QPointF position;
    QSizeF size{120, 80};
    bool enabled = true;
    QJsonObject params;           // 保留表达式原文
    QJsonArray inputBindings;     // {slot, sourceModuleId, sourcePort}
    QJsonObject payload;          // 节点专有键
};

struct GraphEdge {
    EdgeUid uid;
    NodeUid from;
    int fromPort = 0;
    int legacyFromId = -1;
    NodeUid to;
    int toPort = 0;
    int legacyToId = -1;
};

struct GraphDocument {
    int graphVersion = 1;
    QString flowName;
    QVector<GraphNode> nodes;
    QVector<GraphEdge> edges;
    QJsonObject extras;
    QHash<NodeUid, int> legacyModuleIds;   // uid -> 旧 moduleId
};

enum class IssueCode {
    DuplicateNodeUid, DuplicateEdgeUid, DuplicateModuleId, DanglingEdge,
    MissingTypeId, UnknownTypeId, InvalidPortIndex, InvalidModuleId,
    InvalidCycle, InvalidUid, BadVersion, InvalidBinding, DuplicateEdge
};

struct ValidationIssue {
    IssueCode code = IssueCode::MissingTypeId;   // 占位默认；实际结果均由 validate 填写
    QString subject;
    QString message;
};

using TypeIdKnown = std::function<bool(const QString &)>;
/// 返回节点端口数。input 计数包含画布端口与逻辑订阅槽；output 为可读取的输出端口数。
using PortCountOf = std::function<int(const NodeUid &, bool isOutput)>;
/// 可选：返回节点画布输入端口数，用于区分连线（只允许真实端口）与订阅（只允许逻辑槽）。
using VisualInputCountOf = std::function<int(const NodeUid &)>;
struct ValidateConfig {
    TypeIdKnown isKnownTypeId;
    PortCountOf portCount;
    VisualInputCountOf visualInputCount;
    bool requireUniqueModuleId = true;
    bool allowCycle = false;
};

inline NodeUid makeNodeUid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
inline EdgeUid makeEdgeUid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

inline GraphNode *node(GraphDocument &doc, const NodeUid &uid)
{
    for (auto &n : doc.nodes) if (n.uid == uid) return &n;
    return nullptr;
}
inline const GraphNode *node(const GraphDocument &doc, const NodeUid &uid)
{
    for (const auto &n : doc.nodes) if (n.uid == uid) return &n;
    return nullptr;
}
inline GraphEdge *edge(GraphDocument &doc, const EdgeUid &uid)
{
    for (auto &e : doc.edges) if (e.uid == uid) return &e;
    return nullptr;
}
inline const GraphEdge *edge(const GraphDocument &doc, const EdgeUid &uid)
{
    for (const auto &e : doc.edges) if (e.uid == uid) return &e;
    return nullptr;
}
inline NodeUid uidForModuleId(const GraphDocument &doc, int moduleId)
{
    for (const auto &n : doc.nodes) if (n.moduleId == moduleId) return n.uid;
    // 旧 moduleId 只允许解析到仍存在且唯一的节点；删除节点留下的历史 id 不能复活成依赖。
    NodeUid legacyMatch;
    for (auto it = doc.legacyModuleIds.cbegin(); it != doc.legacyModuleIds.cend(); ++it) {
        if (it.value() != moduleId || !node(doc, it.key()))
            continue;
        if (!legacyMatch.isEmpty())
            return NodeUid();
        legacyMatch = it.key();
    }
    return legacyMatch;
}
inline int moduleIdForUid(const GraphDocument &doc, const NodeUid &uid)
{
    if (const auto *n = node(doc, uid)) return n->moduleId;
    return doc.legacyModuleIds.value(uid, 0);
}

/// 参数原文中的旧模块号引用：{模块号} / {模块号.字段}。
/// 只提取数字模块引用，{global.名称} 不属于节点间依赖。
inline QSet<int> referencedModuleIds(const GraphNode &node)
{
    static const QRegularExpression pattern(
        QStringLiteral(R"(\{(\d+)(?:\.[^{}]+)?\})"));
    QSet<int> moduleIds;
    for (auto it = node.params.constBegin(); it != node.params.constEnd(); ++it) {
        // 与 NodeResultFields.h 的 isNodeReasonKey 同口径；domain 头不得依赖 UI/节点层。
        if (it.key() == QLatin1String("lastError") || it.key().endsWith(QLatin1String("Note")))
            continue;
        if (!it.value().isString())
            continue;
        auto matches = pattern.globalMatch(it.value().toString());
        while (matches.hasNext()) {
            bool ok = false;
            const int moduleId = matches.next().captured(1).toInt(&ok);
            if (ok && moduleId > 0)
                moduleIds.insert(moduleId);
        }
    }
    return moduleIds;
}

/// OP-032：参数文本引用的"目标模块缺失/自引用"统一诊断（单一事实源）。
/// 工程加载预诊断与计划编译共用同一函数，避免两处各写正则/口径分叉。
/// 只诊断不改文档；沿用 referencedModuleIds 的提取口径（含 reason 字段排除）。
inline QVector<ValidationIssue> missingReferenceIssues(const GraphDocument &doc)
{
    QVector<ValidationIssue> issues;
    for (const auto &n : doc.nodes) {
        const QSet<int> references = referencedModuleIds(n);
        for (int sourceModuleId : references) {
            const NodeUid sourceUid = uidForModuleId(doc, sourceModuleId);
            if (sourceUid.isEmpty() || !node(doc, sourceUid)) {
                issues.append(ValidationIssue{IssueCode::InvalidBinding, n.uid,
                    QStringLiteral("参数引用的模块 %1 不存在").arg(sourceModuleId)});
            } else if (sourceUid == n.uid) {
                issues.append(ValidationIssue{IssueCode::InvalidCycle, n.uid,
                    QStringLiteral("节点不能通过参数引用自身")});
            }
        }
    }
    return issues;
}

/// 逻辑订阅的结构诊断（不依赖注册表端口数量）。
/// 加载预诊断与 validate 共用，保证“模块不存在/自订阅/重复槽位”口径一致；
/// 槽位是否落在逻辑区、源/目标端口是否越界仍由带 portCount 的 validate 检查。
inline QVector<ValidationIssue> invalidSubscriptionIssues(const GraphDocument &doc)
{
    QVector<ValidationIssue> issues;
    for (const auto &n : doc.nodes) {
        const QJsonArray bindings = n.inputBindings;
        QSet<int> boundSlots;
        for (const auto &value : bindings) {
            const QJsonObject binding = value.toObject();
            const int slot = binding.value(QStringLiteral("slot")).toInt(-1);
            const int sourceModuleId = binding.value(QStringLiteral("sourceModuleId")).toInt(-1);
            const int sourcePort = binding.value(QStringLiteral("sourcePort")).toInt(0);
            const NodeUid sourceUid = uidForModuleId(doc, sourceModuleId);
            if (slot < 0 || sourceUid.isEmpty() || !node(doc, sourceUid) || sourcePort < 0
                || sourceUid == n.uid) {
                issues.append(ValidationIssue{IssueCode::InvalidBinding, n.uid,
                    QStringLiteral("订阅绑定的槽位、源模块号或源端口无效")});
                continue;
            }
            if (boundSlots.contains(slot)) {
                issues.append(ValidationIssue{IssueCode::InvalidBinding, n.uid,
                    QStringLiteral("同一输入槽存在重复订阅")});
                continue;
            }
            boundSlots.insert(slot);
        }
    }
    return issues;
}

/// 将诊断转成可展示文本：去重键包含 subject/code/message，不能只按 message 合并。
/// 否则不同节点引用同一缺失模块时，“N 项”会少计且丢失需要修复的节点位置。
inline QStringList formatValidationIssues(const GraphDocument &doc,
                                          const QVector<ValidationIssue> &issues)
{
    QStringList lines;
    QSet<QString> seen;
    for (const ValidationIssue &issue : issues) {
        const QString key = issue.subject + QLatin1Char('\x1f')
            + QString::number(static_cast<int>(issue.code)) + QLatin1Char('\x1f')
            + issue.message;
        if (seen.contains(key))
            continue;
        seen.insert(key);
        const GraphNode *subjectNode = node(doc, issue.subject);
        if (!subjectNode) {
            lines.append(issue.message);
            continue;
        }
        const QString label = subjectNode->name.isEmpty()
            ? QStringLiteral("节点[%1]").arg(subjectNode->moduleId)
            : QStringLiteral("节点[%1] %2").arg(subjectNode->moduleId).arg(subjectNode->name);
        lines.append(QStringLiteral("%1：%2").arg(label, issue.message));
    }
    return lines;
}

inline NodeUid addNode(GraphDocument &doc, QString typeId, int moduleId, QString name,
                       QJsonObject params = {}, QPointF pos = {})
{
    GraphNode n;
    n.uid = makeNodeUid();
    n.typeId = std::move(typeId);
    n.moduleId = moduleId;
    n.name = std::move(name);
    n.params = std::move(params);
    n.position = pos;
    doc.nodes.append(n);
    doc.legacyModuleIds.insert(n.uid, moduleId);
    return n.uid;
}

inline bool removeNode(GraphDocument &doc, const NodeUid &uid)
{
    bool removed = false;
    for (int i = doc.nodes.size() - 1; i >= 0; --i) {
        if (doc.nodes[i].uid == uid) { doc.nodes.remove(i); removed = true; }
    }
    for (int i = doc.edges.size() - 1; i >= 0; --i) {
        if (doc.edges[i].from == uid || doc.edges[i].to == uid) doc.edges.remove(i);
    }
    return removed;
}

inline bool setNodeParams(GraphDocument &doc, const NodeUid &uid, const QJsonObject &patch)
{
    GraphNode *n = node(doc, uid);
    if (!n) return false;
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it)
        n->params.insert(it.key(), it.value());
    return true;
}

inline EdgeUid addEdge(GraphDocument &doc, const NodeUid &from, int fromPort,
                       const NodeUid &to, int toPort)
{
    if (!node(doc, from) || !node(doc, to)) return EdgeUid();
    GraphEdge e;
    e.uid = makeEdgeUid();
    e.from = from;
    e.fromPort = fromPort;
    e.to = to;
    e.toPort = toPort;
    e.legacyFromId = moduleIdForUid(doc, from);
    e.legacyToId = moduleIdForUid(doc, to);
    doc.edges.append(e);
    return e.uid;
}

inline bool removeEdge(GraphDocument &doc, const EdgeUid &uid)
{
    for (int i = 0; i < doc.edges.size(); ++i) {
        if (doc.edges[i].uid == uid) { doc.edges.remove(i); return true; }
    }
    return false;
}

inline QHash<int, int> legacyToCurrentModuleIds(const GraphDocument &doc)
{
    QHash<int, int> out;
    QSet<int> ambiguous;
    for (auto it = doc.legacyModuleIds.cbegin(); it != doc.legacyModuleIds.cend(); ++it) {
        const int current = moduleIdForUid(doc, it.key());
        const int legacy = it.value();
        if (legacy <= 0 || current <= 0 || ambiguous.contains(legacy))
            continue;
        const auto existing = out.constFind(legacy);
        if (existing != out.cend() && existing.value() != current) {
            out.remove(legacy);
            ambiguous.insert(legacy);
            continue;
        }
        out.insert(legacy, current);
    }
    return out;
}

inline QString remapModuleReferenceText(const QString &text, const QHash<int, int> &moduleIds)
{
    static const QRegularExpression referencePattern(
        QStringLiteral(R"(\{([0-9]+)\.([^{}]+)\})"));
    QString result;
    qsizetype copiedThrough = 0;
    auto iterator = referencePattern.globalMatch(text);
    while (iterator.hasNext()) {
        const auto match = iterator.next();
        bool ok = false;
        const int legacy = match.captured(1).toInt(&ok);
        if (!ok || !moduleIds.contains(legacy))
            continue;
        result += text.mid(copiedThrough, match.capturedStart() - copiedThrough);
        result += QLatin1Char('{') + QString::number(moduleIds.value(legacy)) +
                  QLatin1Char('.') + match.captured(2) + QLatin1Char('}');
        copiedThrough = match.capturedEnd();
    }
    if (copiedThrough == 0)
        return text;
    result += text.mid(copiedThrough);
    return result;
}

inline QJsonValue remapModuleReferences(const QJsonValue &value,
                                        const QHash<int, int> &moduleIds)
{
    if (value.isString())
        return remapModuleReferenceText(value.toString(), moduleIds);
    if (value.isArray()) {
        QJsonArray remapped;
        for (const auto &item : value.toArray())
            remapped.append(remapModuleReferences(item, moduleIds));
        return remapped;
    }
    if (value.isObject()) {
        QJsonObject remapped;
        const auto object = value.toObject();
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
            remapped.insert(it.key(), remapModuleReferences(it.value(), moduleIds));
        return remapped;
    }
    return value;
}

inline int remapModuleId(int moduleId, const QHash<int, int> &moduleIds)
{
    return moduleIds.value(moduleId, moduleId);
}

inline QJsonArray remapInputBindingModuleIds(const QJsonArray &bindings,
                                             const QHash<int, int> &moduleIds)
{
    QJsonArray remapped;
    for (const auto &value : bindings) {
        QJsonObject binding = value.toObject();
        const QJsonValue source = binding.value(QStringLiteral("sourceModuleId"));
        if (source.isDouble()) {
            const int oldId = source.toInt(-1);
            if (oldId > 0)
                binding.insert(QStringLiteral("sourceModuleId"),
                               remapModuleId(oldId, moduleIds));
        }
        remapped.append(binding);
    }
    return remapped;
}

inline QJsonObject remapSceneExtrasModuleIds(const QJsonObject &extras,
                                             const QHash<int, int> &moduleIds)
{
    QJsonObject remapped = extras;
    for (const QString &key : {QStringLiteral("nodeGroups"), QStringLiteral("subFlows")}) {
        const QJsonValue recordsValue = remapped.value(key);
        if (!recordsValue.isArray())
            continue;
        QJsonArray records;
        for (const auto &value : recordsValue.toArray()) {
            QJsonObject record = value.toObject();
            if (record.contains(QStringLiteral("members"))) {
                QJsonArray members;
                for (const auto &member : record.value(QStringLiteral("members")).toArray()) {
                    if (!member.isDouble()) {
                        members.append(member);
                        continue;
                    }
                    const int oldId = member.toInt(-1);
                    if (oldId > 0)
                        members.append(remapModuleId(oldId, moduleIds));
                    else
                        members.append(member);
                }
                record.insert(QStringLiteral("members"), members);
            }
            if (key == QStringLiteral("subFlows")) {
                for (const QString &endpoint : {QStringLiteral("input"), QStringLiteral("output")}) {
                    const QJsonValue oldValue = record.value(endpoint);
                    if (oldValue.isDouble()) {
                        const int oldId = oldValue.toInt(-1);
                        if (oldId > 0)
                            record.insert(endpoint, remapModuleId(oldId, moduleIds));
                    }
                }
            }
            records.append(record);
        }
        remapped.insert(key, records);
    }
    return remapped;
}

inline QVector<ValidationIssue> validate(const GraphDocument &doc, const ValidateConfig &cfg = {})
{
    QVector<ValidationIssue> issues;
    auto add = [&issues](IssueCode code, const QString &subject, const QString &message) {
        issues.append(ValidationIssue{code, subject, message});
    };
    if (doc.graphVersion != 1)
        add(IssueCode::BadVersion, QStringLiteral("graphVersion"), QStringLiteral("不支持的图文档版本"));
    QSet<NodeUid> uids;
    QSet<int> moduleIds;
    for (const auto &n : doc.nodes) {
        if (n.uid.isEmpty()) add(IssueCode::InvalidUid, n.uid, QStringLiteral("节点 uid 为空"));
        if (uids.contains(n.uid)) add(IssueCode::DuplicateNodeUid, n.uid, QStringLiteral("节点 uid 重复"));
        uids.insert(n.uid);
        if (cfg.requireUniqueModuleId) {
            if (n.moduleId <= 0) add(IssueCode::InvalidModuleId, n.uid, QStringLiteral("模块号无效"));
            if (moduleIds.contains(n.moduleId))
                add(IssueCode::DuplicateModuleId, n.uid, QStringLiteral("模块号重复"));
            moduleIds.insert(n.moduleId);
        }
        if (n.typeId.isEmpty()) add(IssueCode::MissingTypeId, n.uid, QStringLiteral("缺少类型 ID"));
        else if (cfg.isKnownTypeId && !cfg.isKnownTypeId(n.typeId))
            add(IssueCode::UnknownTypeId, n.uid, QStringLiteral("类型 ID 未注册"));
    }

    QSet<EdgeUid> edgeUids;
    QSet<QString> edgeTopologyKeys;
    for (const auto &e : doc.edges) {
        if (e.uid.isEmpty()) add(IssueCode::InvalidUid, e.uid, QStringLiteral("连线 uid 为空"));
        if (edgeUids.contains(e.uid)) add(IssueCode::DuplicateEdgeUid, e.uid, QStringLiteral("连线 uid 重复"));
        edgeUids.insert(e.uid);
        if (!node(doc, e.from) || !node(doc, e.to))
            add(IssueCode::DanglingEdge, e.uid, QStringLiteral("连线端点不存在"));
        if (e.fromPort < 0 || e.toPort < 0)
            add(IssueCode::InvalidPortIndex, e.uid, QStringLiteral("端口下标为负"));
        if (cfg.portCount) {
            const int outputs = cfg.portCount(e.from, true);
            const int inputs = cfg.portCount(e.to, false);
            if (outputs < 0 || inputs < 0
                || e.fromPort >= outputs || e.toPort >= inputs)
                add(IssueCode::InvalidPortIndex, e.uid, QStringLiteral("端口下标越界"));
            // 目标端口数取不到契约（-1）时上面已报越界，不再追加误导性的“订阅槽”诊断。
            if (cfg.visualInputCount && inputs >= 0
                && e.toPort >= cfg.visualInputCount(e.to))
                add(IssueCode::InvalidPortIndex, e.uid,
                    QStringLiteral("画布连线不能接入逻辑订阅槽"));
        }
        // 同一对源端口→目标端口只允许一条连线；重复边会让数据传播顺序依赖边表顺序。
        const QString topologyKey = e.from + QLatin1Char('|') + QString::number(e.fromPort)
            + QLatin1Char('|') + e.to + QLatin1Char('|') + QString::number(e.toPort);
        if (edgeTopologyKeys.contains(topologyKey)) {
            add(IssueCode::DuplicateEdge, e.uid, QStringLiteral("重复连线"));
        } else {
            edgeTopologyKeys.insert(topologyKey);
        }
    }

    // 文本参数引用与订阅共用“模块号必须存在”的事实源；数字花括号保留给模块引用。
    // OP-032：委托给 missingReferenceIssues，工程加载/计划编译预诊断调用同一函数。
    for (const ValidationIssue &issue : missingReferenceIssues(doc))
        add(issue.code, issue.subject, issue.message);

    // 逻辑订阅绑定：{slot, sourceModuleId, sourcePort}。结构规则与加载预诊断共用；
    // 这里只额外检查注册表才能回答的逻辑槽位/端口越界。
    for (const ValidationIssue &issue : invalidSubscriptionIssues(doc))
        add(issue.code, issue.subject, issue.message);
    for (const auto &n : doc.nodes) {
        const QJsonArray bindings = n.inputBindings;
        QSet<int> boundSlots;
        for (const auto &value : bindings) {
            const QJsonObject binding = value.toObject();
            const int slot = binding.value(QStringLiteral("slot")).toInt(-1);
            const int sourceModuleId = binding.value(QStringLiteral("sourceModuleId")).toInt(-1);
            const int sourcePort = binding.value(QStringLiteral("sourcePort")).toInt(0);
            const NodeUid sourceUid = uidForModuleId(doc, sourceModuleId);
            if (slot < 0 || sourceUid.isEmpty() || !node(doc, sourceUid) || sourcePort < 0
                || sourceUid == n.uid) {
                continue;   // 结构错误已由 invalidSubscriptionIssues 报告
            }
            if (boundSlots.contains(slot))
                continue;   // 重复槽位已由共享函数报告
            boundSlots.insert(slot);
            if (cfg.portCount) {
                const int inputCount = cfg.portCount(n.uid, false);
                const int outputCount = cfg.portCount(sourceUid, true);
                const int visualInputs = cfg.visualInputCount ? cfg.visualInputCount(n.uid) : 0;
                // 0 是合法端口数；只有回调无法解析节点时才会与“越界”混淆。
                if (inputCount < 0 || outputCount < 0
                    || slot < visualInputs || slot >= inputCount
                    || sourcePort >= outputCount) {
                    add(IssueCode::InvalidBinding, n.uid,
                        QStringLiteral("订阅槽或源输出端口越界"));
                }
            }
        }
    }
    if (!cfg.allowCycle) {
        // 迭代删入度为零者；剩余节点即处于环中（自环也算）。
        // 入度同时包含画布边与逻辑订阅，避免订阅依赖形成环却未被发现。
        QHash<NodeUid, int> indegree;
        for (const auto &n : doc.nodes) indegree.insert(n.uid, 0);
        for (const auto &e : doc.edges) if (indegree.contains(e.to)) indegree[e.to] += 1;
        for (const auto &n : doc.nodes) {
            for (const auto &value : n.inputBindings) {
                const auto b = value.toObject();
                const NodeUid sourceUid =
                    uidForModuleId(doc, b.value(QStringLiteral("sourceModuleId")).toInt(-1));
                if (indegree.contains(n.uid) && indegree.contains(sourceUid))
                    indegree[n.uid] += 1;
            }
            for (int sourceModuleId : referencedModuleIds(n)) {
                const NodeUid sourceUid = uidForModuleId(doc, sourceModuleId);
                if (sourceUid != n.uid && indegree.contains(n.uid) && indegree.contains(sourceUid))
                    indegree[n.uid] += 1;
            }
        }
        bool progressed = true;
        while (progressed) {
            progressed = false;
            for (auto it = indegree.begin(); it != indegree.end();) {
                if (it.value() == 0) {
                    for (const auto &e : doc.edges)
                        if (e.from == it.key() && indegree.contains(e.to)) --indegree[e.to];
                    // 同步删除以该节点为源的订阅入度；只减目标仍在集合中的计数。
                    for (const auto &target : doc.nodes) {
                        for (const auto &value : target.inputBindings) {
                            const auto b = value.toObject();
                            const NodeUid sourceUid = uidForModuleId(
                                doc, b.value(QStringLiteral("sourceModuleId")).toInt(-1));
                            if (sourceUid == it.key() && indegree.contains(target.uid))
                                --indegree[target.uid];
                        }
                        for (int sourceModuleId : referencedModuleIds(target)) {
                            const NodeUid sourceUid = uidForModuleId(doc, sourceModuleId);
                            if (sourceUid != target.uid && sourceUid == it.key()
                                && indegree.contains(target.uid)) {
                                --indegree[target.uid];
                            }
                        }
                    }
                    it = indegree.erase(it);
                    progressed = true;
                } else ++it;
            }
        }
        if (!indegree.isEmpty()) add(IssueCode::InvalidCycle, QStringLiteral("cycle"), QStringLiteral("图中存在环"));
    }
    return issues;
}

inline bool isValid(const GraphDocument &doc, const ValidateConfig &cfg = {})
{
    return validate(doc, cfg).isEmpty();
}

inline QJsonObject toJson(const GraphDocument &doc)
{
    QJsonObject root;
    root[QStringLiteral("graphVersion")] = doc.graphVersion;
    root[QStringLiteral("flowName")] = doc.flowName;
    root[QStringLiteral("extras")] = doc.extras;
    QJsonArray legacy;
    QList<NodeUid> legacyUids = doc.legacyModuleIds.keys();
    std::sort(legacyUids.begin(), legacyUids.end());
    for (const NodeUid &uid : legacyUids) {
        QJsonObject one;
        one[QStringLiteral("uid")] = uid;
        one[QStringLiteral("moduleId")] = doc.legacyModuleIds.value(uid);
        legacy.append(one);
    }
    root[QStringLiteral("legacyIds")] = legacy;
    QJsonArray nodesArr;
    for (const auto &n : doc.nodes) {
        QJsonObject obj = n.payload;
        obj[QStringLiteral("uid")] = n.uid;
        obj[QStringLiteral("moduleId")] = n.moduleId;
        obj[QStringLiteral("typeId")] = n.typeId;
        obj[QStringLiteral("nodeType")] = n.legacyNodeType;
        obj[QStringLiteral("nodeName")] = n.name;
        obj[QStringLiteral("position")] = QJsonObject{{QStringLiteral("x"), n.position.x()},
                                                      {QStringLiteral("y"), n.position.y()}};
        obj[QStringLiteral("size")] = QJsonObject{{QStringLiteral("width"), n.size.width()},
                                                  {QStringLiteral("height"), n.size.height()}};
        obj[QStringLiteral("enabled")] = n.enabled;
        obj[QStringLiteral("params")] = n.params;
        obj[QStringLiteral("inputBindings")] = n.inputBindings;
        nodesArr.append(obj);
    }
    root[QStringLiteral("nodes")] = nodesArr;
    QJsonArray edgesArr;
    for (const auto &e : doc.edges) {
        edgesArr.append(QJsonObject{{QStringLiteral("uid"), e.uid},
                                    {QStringLiteral("fromUid"), e.from},
                                    {QStringLiteral("fromPort"), e.fromPort},
                                    {QStringLiteral("legacyFromId"), e.legacyFromId},
                                    {QStringLiteral("toUid"), e.to},
                                    {QStringLiteral("toPort"), e.toPort},
                                    {QStringLiteral("legacyToId"), e.legacyToId}});
    }
    root[QStringLiteral("edges")] = edgesArr;
    return root;
}

inline GraphDocument fromJson(const QJsonObject &root, QString *error = nullptr)
{
    GraphDocument doc;
    doc.graphVersion = root.value(QStringLiteral("graphVersion")).toInt(1);
    if (doc.graphVersion != 1) {
        if (error) *error = QStringLiteral("不支持的图文档版本");
        return doc;
    }
    doc.flowName = root.value(QStringLiteral("flowName")).toString();
    doc.extras = root.value(QStringLiteral("extras")).toObject();
    const QJsonArray legacy = root.value(QStringLiteral("legacyIds")).toArray();
    for (const auto &v : legacy) {
        const auto obj = v.toObject();
        doc.legacyModuleIds.insert(obj.value(QStringLiteral("uid")).toString(),
                                   obj.value(QStringLiteral("moduleId")).toInt());
    }
    const QJsonArray nodes = root.value(QStringLiteral("nodes")).toArray();
    for (const auto &v : nodes) {
        const auto obj = v.toObject();
        GraphNode n;
        n.uid = obj.value(QStringLiteral("uid")).toString();
        if (n.uid.isEmpty()) n.uid = makeNodeUid();
        n.moduleId = obj.value(QStringLiteral("moduleId")).toInt();
        n.typeId = obj.value(QStringLiteral("typeId")).toString();
        n.legacyNodeType = obj.value(QStringLiteral("nodeType")).toInt(-1);
        n.name = obj.value(QStringLiteral("nodeName")).toString();
        n.position = QPointF(obj.value(QStringLiteral("position")).toObject().value(QStringLiteral("x")).toDouble(),
                             obj.value(QStringLiteral("position")).toObject().value(QStringLiteral("y")).toDouble());
        n.size = QSizeF(obj.value(QStringLiteral("size")).toObject().value(QStringLiteral("width")).toDouble(120),
                        obj.value(QStringLiteral("size")).toObject().value(QStringLiteral("height")).toDouble(80));
        n.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        n.params = obj.value(QStringLiteral("params")).toObject();
        n.inputBindings = obj.value(QStringLiteral("inputBindings")).toArray();
        QJsonObject payload = obj;
        for (const char *key : {"uid", "moduleId", "typeId", "nodeType", "nodeName",
                                "position", "size", "enabled", "params", "inputBindings"})
            payload.remove(QString::fromLatin1(key));
        n.payload = payload;
        doc.nodes.append(n);
        doc.legacyModuleIds.insert(n.uid, n.moduleId);
    }
    const QJsonArray edges = root.value(QStringLiteral("edges")).toArray();
    for (const auto &v : edges) {
        const auto obj = v.toObject();
        GraphEdge e;
        e.uid = obj.value(QStringLiteral("uid")).toString();
        if (e.uid.isEmpty()) e.uid = makeEdgeUid();
        e.from = obj.value(QStringLiteral("fromUid")).toString();
        e.fromPort = obj.value(QStringLiteral("fromPort")).toInt();
        e.legacyFromId = obj.value(QStringLiteral("legacyFromId")).toInt(-1);
        e.to = obj.value(QStringLiteral("toUid")).toString();
        e.toPort = obj.value(QStringLiteral("toPort")).toInt();
        e.legacyToId = obj.value(QStringLiteral("legacyToId")).toInt(-1);
        doc.edges.append(e);
    }
    return doc;
}

/// 旧场景 JSON：nodes 的 "id" 是文件内局部下标，connections 用 sourceNode/targetNode 指向它。
inline GraphDocument fromLegacySceneJson(const QJsonObject &scene, QString *error = nullptr)
{
    if (error) error->clear();
    GraphDocument doc;
    doc.flowName = scene.value(QStringLiteral("flowName")).toString();
    QHash<int, NodeUid> byFileId;
    QHash<NodeUid, int> byUid;
    QSet<int> fileIds;
    const QJsonArray nodes = scene.value(QStringLiteral("nodes")).toArray();
    for (const auto &v : nodes) {
        const auto obj = v.toObject();
        const int fileId = obj.value(QStringLiteral("id")).toInt(-1);
        if (fileId < 0 || fileIds.contains(fileId)) {
            if (error) {
                *error = fileId < 0
                             ? QStringLiteral("旧节点缺少有效的文件内编号")
                             : QStringLiteral("旧节点文件内编号重复");
            }
            return {};
        }
        fileIds.insert(fileId);

        GraphNode n;
        n.uid = obj.value(QStringLiteral("uid")).toString();
        if (n.uid.isEmpty()) n.uid = makeNodeUid();
        if (byUid.contains(n.uid)) {
            if (error) *error = QStringLiteral("旧节点稳定 UID 重复");
            return {};
        }
        n.moduleId = obj.value(QStringLiteral("moduleId")).toInt();
        n.typeId = obj.value(QStringLiteral("typeId")).toString();
        n.legacyNodeType = obj.value(QStringLiteral("nodeType")).toInt(-1);
        n.name = obj.value(QStringLiteral("nodeName")).toString();
        n.position = QPointF(obj.value(QStringLiteral("position")).toObject().value(QStringLiteral("x")).toDouble(),
                             obj.value(QStringLiteral("position")).toObject().value(QStringLiteral("y")).toDouble());
        n.size = QSizeF(obj.value(QStringLiteral("size")).toObject().value(QStringLiteral("width")).toDouble(120),
                        obj.value(QStringLiteral("size")).toObject().value(QStringLiteral("height")).toDouble(80));
        n.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        n.params = obj.value(QStringLiteral("params")).toObject();
        n.inputBindings = obj.value(QStringLiteral("inputBindings")).toArray();
        QJsonObject payload = obj;
        for (const char *key : {"id", "uid", "moduleId", "typeId", "nodeType", "nodeName",
                                "position", "size", "enabled", "params", "inputBindings"})
            payload.remove(QString::fromLatin1(key));
        n.payload = payload;
        doc.nodes.append(n);
        doc.legacyModuleIds.insert(n.uid, n.moduleId);
        byFileId.insert(fileId, n.uid);
        byUid.insert(n.uid, fileId);
    }
    const QJsonArray edges = scene.value(QStringLiteral("connections")).toArray();
    for (const auto &v : edges) {
        const auto obj = v.toObject();
        GraphEdge e;
        e.uid = obj.value(QStringLiteral("uid")).toString();
        if (e.uid.isEmpty()) e.uid = makeEdgeUid();
        const int fromId = obj.value(QStringLiteral("sourceNode")).toInt(-1);
        const int toId = obj.value(QStringLiteral("targetNode")).toInt(-1);
        e.legacyFromId = fromId;
        e.legacyToId = toId;
        const QString fromUid = obj.value(QStringLiteral("sourceUid")).toString();
        const QString toUid = obj.value(QStringLiteral("targetUid")).toString();
        if (!fromUid.isEmpty() || !toUid.isEmpty()) {
            if (fromUid.isEmpty() || toUid.isEmpty() ||
                !byUid.contains(fromUid) || !byUid.contains(toUid)) {
                if (error) *error = QStringLiteral("连线指向不存在的稳定节点 UID");
                return {};
            }
            e.from = fromUid;
            e.to = toUid;
        } else {
            if (!byFileId.contains(fromId) || !byFileId.contains(toId)) {
                if (error) *error = QStringLiteral("连线指向不存在的旧节点编号");
                return {};
            }
            e.from = byFileId.value(fromId);
            e.to = byFileId.value(toId);
        }
        e.fromPort = obj.value(QStringLiteral("sourcePortIndex")).toInt();
        e.toPort = obj.value(QStringLiteral("targetPortIndex")).toInt();
        doc.edges.append(e);
    }
    for (auto it = scene.constBegin(); it != scene.constEnd(); ++it) {
        if (it.key() != QStringLiteral("nodes") &&
            it.key() != QStringLiteral("connections"))
            doc.extras.insert(it.key(), it.value());
    }
    return doc;
}

inline QJsonObject toLegacySceneJson(const GraphDocument &doc)
{
    QJsonObject scene;
    const QHash<int, int> moduleIds = legacyToCurrentModuleIds(doc);
    QJsonArray nodesArr;
    int fileId = 0;
    QHash<NodeUid, int> byUid;
    for (const auto &n : doc.nodes) {
        QJsonObject obj = n.payload;
        obj[QStringLiteral("id")] = fileId;
        obj[QStringLiteral("uid")] = n.uid;
        obj[QStringLiteral("moduleId")] = n.moduleId;
        obj[QStringLiteral("nodeType")] = n.legacyNodeType;
        obj[QStringLiteral("nodeName")] = n.name;
        if (!n.typeId.isEmpty()) obj[QStringLiteral("typeId")] = n.typeId;
        obj[QStringLiteral("position")] = QJsonObject{{QStringLiteral("x"), n.position.x()},
                                                      {QStringLiteral("y"), n.position.y()}};
        obj[QStringLiteral("size")] = QJsonObject{{QStringLiteral("width"), n.size.width()},
                                                  {QStringLiteral("height"), n.size.height()}};
        obj[QStringLiteral("enabled")] = n.enabled;
        obj[QStringLiteral("params")] = remapModuleReferences(n.params, moduleIds);
        obj[QStringLiteral("inputBindings")] =
            remapInputBindingModuleIds(n.inputBindings, moduleIds);
        nodesArr.append(obj);
        byUid.insert(n.uid, fileId++);
    }
    scene[QStringLiteral("nodes")] = nodesArr;
    QJsonArray edgesArr;
    for (const auto &e : doc.edges) {
        edgesArr.append(QJsonObject{{QStringLiteral("uid"), e.uid},
                                    {QStringLiteral("sourceUid"), e.from},
                                    {QStringLiteral("targetUid"), e.to},
                                    {QStringLiteral("sourceNode"), byUid.value(e.from, -1)},
                                    {QStringLiteral("sourcePortIndex"), e.fromPort},
                                    {QStringLiteral("targetNode"), byUid.value(e.to, -1)},
                                    {QStringLiteral("targetPortIndex"), e.toPort}});
    }
    scene[QStringLiteral("connections")] = edgesArr;
    const QJsonObject remappedExtras = remapSceneExtrasModuleIds(doc.extras, moduleIds);
    for (auto it = remappedExtras.constBegin(); it != remappedExtras.constEnd(); ++it) {
        if (it.key() != QStringLiteral("nodes") &&
            it.key() != QStringLiteral("connections"))
            scene.insert(it.key(), it.value());
    }
    scene.insert(QStringLiteral("flowName"), doc.flowName);
    return scene;
}

/// 引用文本保持旧语法：{uid.键} 归一为 {moduleId.键}；无花括号机器键原样保留。
inline QString normalizeRefText(const QString &text, const GraphDocument &doc)
{
    QString out = text;
    int pos = 0;
    while ((pos = out.indexOf(QStringLiteral("{"), pos)) >= 0) {
        const int end = out.indexOf(QStringLiteral("}"), pos);
        if (end < 0) break;
        const QString inner = out.mid(pos + 1, end - pos - 1);
        const int dot = inner.indexOf(QStringLiteral("."));
        if (dot > 0) {
            const QString head = inner.left(dot);
            const int moduleId = moduleIdForUid(doc, head);
            if (moduleId > 0 && head != QString::number(moduleId)) {
                const QString replacement =
                    QStringLiteral("{%1.%2}").arg(moduleId).arg(inner.mid(dot + 1));
                out.replace(pos, end - pos + 1, replacement);
                pos += replacement.size();
                continue;
            }
        }
        pos = end + 1;
    }
    return out;
}

inline QString denormalizeRefText(const QString &text, const GraphDocument &)
{
    return text;   // v1：旧语法是唯一语法，反向保持原样
}

} // namespace vfp::domain
