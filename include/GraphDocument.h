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
#include <functional>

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
    InvalidCycle, InvalidUid, BadVersion
};

struct ValidationIssue {
    IssueCode code = IssueCode::MissingTypeId;   // 占位默认；实际结果均由 validate 填写
    QString subject;
    QString message;
};

using TypeIdKnown = std::function<bool(const QString &)>;
using PortCountOf = std::function<int(const NodeUid &, bool isOutput)>;
struct ValidateConfig {
    TypeIdKnown isKnownTypeId;
    PortCountOf portCount;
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
inline NodeUid uidForModuleId(const GraphDocument &doc, int moduleId)
{
    for (const auto &n : doc.nodes) if (n.moduleId == moduleId) return n.uid;
    for (auto it = doc.legacyModuleIds.cbegin(); it != doc.legacyModuleIds.cend(); ++it)
        if (it.value() == moduleId) return it.key();
    return NodeUid();
}
inline int moduleIdForUid(const GraphDocument &doc, const NodeUid &uid)
{
    if (const auto *n = node(doc, uid)) return n->moduleId;
    return doc.legacyModuleIds.value(uid, 0);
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
    for (auto it = doc.legacyModuleIds.cbegin(); it != doc.legacyModuleIds.cend(); ++it) {
        const int current = moduleIdForUid(doc, it.key());
        if (current > 0) out.insert(it.value(), current);
    }
    return out;
}

inline QVector<ValidationIssue> validate(const GraphDocument &doc, const ValidateConfig &cfg = {})
{
    QVector<ValidationIssue> issues;
    auto add = [&issues](IssueCode code, const QString &subject, const QString &message) {
        issues.append(ValidationIssue{code, subject, message});
    };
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
    for (const auto &e : doc.edges) {
        if (e.uid.isEmpty()) add(IssueCode::InvalidUid, e.uid, QStringLiteral("连线 uid 为空"));
        if (edgeUids.contains(e.uid)) add(IssueCode::DuplicateEdgeUid, e.uid, QStringLiteral("连线 uid 重复"));
        edgeUids.insert(e.uid);
        if (!node(doc, e.from) || !node(doc, e.to))
            add(IssueCode::DanglingEdge, e.uid, QStringLiteral("连线端点不存在"));
        if (e.fromPort < 0 || e.toPort < 0)
            add(IssueCode::InvalidPortIndex, e.uid, QStringLiteral("端口下标为负"));
        if (cfg.portCount) {
            if (e.fromPort >= cfg.portCount(e.from, true) || e.toPort >= cfg.portCount(e.to, false))
                add(IssueCode::InvalidPortIndex, e.uid, QStringLiteral("端口下标越界"));
        }
    }
    if (!cfg.allowCycle) {
        // 迭代删入度为零者；剩余节点即处于环中（自环也算）
        QHash<NodeUid, int> indegree;
        for (const auto &n : doc.nodes) indegree.insert(n.uid, 0);
        for (const auto &e : doc.edges) if (indegree.contains(e.to)) indegree[e.to] += 1;
        bool progressed = true;
        while (progressed) {
            progressed = false;
            for (auto it = indegree.begin(); it != indegree.end();) {
                if (it.value() == 0) {
                    for (const auto &e : doc.edges)
                        if (e.from == it.key() && indegree.contains(e.to)) --indegree[e.to];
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
    for (auto it = doc.legacyModuleIds.cbegin(); it != doc.legacyModuleIds.cend(); ++it) {
        QJsonObject one;
        one[QStringLiteral("uid")] = it.key();
        one[QStringLiteral("moduleId")] = it.value();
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
    QHash<int, NodeUid> byFileId;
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
        n.uid = makeNodeUid();
        n.moduleId = obj.value(QStringLiteral("moduleId")).toInt();
        n.typeId = obj.value(QStringLiteral("typeId")).toString();
        n.legacyNodeType = obj.value(QStringLiteral("nodeType")).toInt(-1);
        n.name = obj.value(QStringLiteral("nodeName")).toString();
        n.position = QPointF(obj.value(QStringLiteral("position")).toObject().value(QStringLiteral("x")).toDouble(),
                             obj.value(QStringLiteral("position")).toObject().value(QStringLiteral("y")).toDouble());
        n.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        n.params = obj.value(QStringLiteral("params")).toObject();
        n.inputBindings = obj.value(QStringLiteral("inputBindings")).toArray();
        QJsonObject payload = obj;
        for (const char *key : {"id", "moduleId", "typeId", "nodeType", "nodeName",
                                "position", "size", "enabled", "params", "inputBindings"})
            payload.remove(QString::fromLatin1(key));
        n.payload = payload;
        doc.nodes.append(n);
        doc.legacyModuleIds.insert(n.uid, n.moduleId);
        byFileId.insert(fileId, n.uid);
    }
    const QJsonArray edges = scene.value(QStringLiteral("connections")).toArray();
    for (const auto &v : edges) {
        const auto obj = v.toObject();
        GraphEdge e;
        e.uid = makeEdgeUid();
        const int fromId = obj.value(QStringLiteral("sourceNode")).toInt(-1);
        const int toId = obj.value(QStringLiteral("targetNode")).toInt(-1);
        e.legacyFromId = fromId;
        e.legacyToId = toId;
        if (!byFileId.contains(fromId) || !byFileId.contains(toId)) {
            if (error) *error = QStringLiteral("连线指向不存在的旧节点编号");
            return {};
        }
        e.from = byFileId.value(fromId);
        e.to = byFileId.value(toId);
        e.fromPort = obj.value(QStringLiteral("sourcePortIndex")).toInt();
        e.toPort = obj.value(QStringLiteral("targetPortIndex")).toInt();
        doc.edges.append(e);
    }
    return doc;
}

inline QJsonObject toLegacySceneJson(const GraphDocument &doc)
{
    QJsonObject scene;
    QJsonArray nodesArr;
    int fileId = 0;
    QHash<NodeUid, int> byUid;
    for (const auto &n : doc.nodes) {
        QJsonObject obj = n.payload;
        obj[QStringLiteral("id")] = fileId;
        obj[QStringLiteral("moduleId")] = n.moduleId;
        obj[QStringLiteral("nodeType")] = n.legacyNodeType;
        obj[QStringLiteral("nodeName")] = n.name;
        if (!n.typeId.isEmpty()) obj[QStringLiteral("typeId")] = n.typeId;
        obj[QStringLiteral("position")] = QJsonObject{{QStringLiteral("x"), n.position.x()},
                                                      {QStringLiteral("y"), n.position.y()}};
        obj[QStringLiteral("size")] = QJsonObject{{QStringLiteral("width"), n.size.width()},
                                                  {QStringLiteral("height"), n.size.height()}};
        obj[QStringLiteral("enabled")] = n.enabled;
        obj[QStringLiteral("params")] = n.params;
        obj[QStringLiteral("inputBindings")] = n.inputBindings;
        nodesArr.append(obj);
        byUid.insert(n.uid, fileId++);
    }
    scene[QStringLiteral("nodes")] = nodesArr;
    QJsonArray edgesArr;
    for (const auto &e : doc.edges) {
        edgesArr.append(QJsonObject{{QStringLiteral("sourceNode"), byUid.value(e.from, -1)},
                                    {QStringLiteral("sourcePortIndex"), e.fromPort},
                                    {QStringLiteral("targetNode"), byUid.value(e.to, -1)},
                                    {QStringLiteral("targetPortIndex"), e.toPort}});
    }
    scene[QStringLiteral("connections")] = edgesArr;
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
