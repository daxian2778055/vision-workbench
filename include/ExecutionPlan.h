#pragma once

#include "GraphDocument.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVector>

/// OP-020：执行计划是 GraphDocument 经校验/冻结后的纯值投影。
/// 不持有 NodeBase/QWidget/FlowScene 或全局 current executor；端口传播只用 uid+下标。
namespace vfp::domain {

struct PlanNode {
    NodeUid uid;
    QString typeId;
    int moduleId = 0;
    bool enabled = true;
    QJsonObject params;   ///< 本轮配置值；表达式引用保留原文
    QJsonArray inputBindings; ///< 逻辑槽订阅（从 GraphDocument 冻结，供执行器恢复）
};

struct PlanBinding {
    NodeUid from;
    int fromPort = 0;
    NodeUid to;
    int toPort = 0;
    /// true=逻辑输入槽订阅（无画布连线）；false=画布连线。
    bool logicalSlot = false;
};

struct ExecutionPlan {
    int planVersion = 1;
    QString flowName;
    QVector<PlanNode> nodes;          ///< 已按依赖排序（确定性串行顺序）
    QVector<PlanBinding> bindings;
    QByteArray graphDigest;           ///< 来源图与配置的冻结指纹
    QVector<ValidationIssue> diagnostics;
};

inline int planNodeIndex(const ExecutionPlan &plan, const NodeUid &uid)
{
    for (int i = 0; i < plan.nodes.size(); ++i)
        if (plan.nodes[i].uid == uid) return i;
    return -1;
}

inline QByteArray planDigest(const GraphDocument &doc)
{
    const QJsonObject graph = toJson(doc);
    const QByteArray bytes = QJsonDocument(graph).toJson(QJsonDocument::Compact);
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

/// 只编译合法图：校验失败时返回空计划并把全部诊断带回，调用方不得"带病执行"。
inline ExecutionPlan compilePlan(const GraphDocument &doc,
                                 const ValidateConfig &cfg,
                                 QString *error = nullptr)
{
    ExecutionPlan plan;
    plan.flowName = doc.flowName;
    plan.graphDigest = planDigest(doc);
    plan.diagnostics = validate(doc, cfg);
    if (!plan.diagnostics.isEmpty()) {
        if (error) *error = plan.diagnostics.first().message;
        return plan;
    }

    // Kahn 拓扑排序：画布连线与逻辑订阅都构成数据依赖；用 uid+边表，完全不依赖场景图元
    QHash<NodeUid, int> indegree;
    QHash<NodeUid, QList<NodeUid>> outgoing;
    QVector<PlanBinding> allBindings;
    for (const auto &n : doc.nodes) {
        indegree.insert(n.uid, 0);
        outgoing.insert(n.uid, QList<NodeUid>());
    }
    const auto addDependency = [&indegree, &outgoing](const NodeUid &from, const NodeUid &to) {
        if (!indegree.contains(to) || !outgoing.contains(from))
            return;
        ++indegree[to];
        outgoing[from].append(to);
    };
    for (const auto &e : doc.edges) {
        addDependency(e.from, e.to);
        allBindings.append(PlanBinding{e.from, e.fromPort, e.to, e.toPort, false});
    }
    for (const auto &n : doc.nodes) {
        for (const auto &value : n.inputBindings) {
            const QJsonObject binding = value.toObject();
            const int sourceModuleId = binding.value(QStringLiteral("sourceModuleId")).toInt(-1);
            const NodeUid sourceUid = uidForModuleId(doc, sourceModuleId);
            const int slot = binding.value(QStringLiteral("slot")).toInt(-1);
            const int sourcePort = binding.value(QStringLiteral("sourcePort")).toInt(0);
            addDependency(sourceUid, n.uid);
            allBindings.append(PlanBinding{sourceUid, sourcePort, n.uid, slot, true});
        }
        // 文本参数引用只构成排序依赖，不生成端口传播绑定（logicalSlot 保持 false
        // 也不会被当成画布边，因为 plan.bindings 只用于校验，不驱动 propagateData）。
        for (int sourceModuleId : referencedModuleIds(n)) {
            const NodeUid sourceUid = uidForModuleId(doc, sourceModuleId);
            if (!sourceUid.isEmpty() && sourceUid != n.uid)
                addDependency(sourceUid, n.uid);
        }
    }
    QVector<NodeUid> order;
    QSet<NodeUid> done;
    while (order.size() < doc.nodes.size()) {
        bool progressed = false;
        for (const auto &n : doc.nodes) {
            if (done.contains(n.uid) || indegree.value(n.uid, 1) != 0)
                continue;
            done.insert(n.uid);
            order.append(n.uid);
            for (const auto &next : outgoing.value(n.uid)) {
                if (indegree.contains(next)) --indegree[next];
            }
            progressed = true;
        }
        if (!progressed)
            break;   // validate 已拒环；这里只兜底，不生成半份计划
    }
    if (order.size() != doc.nodes.size()) {
        if (error) *error = QStringLiteral("执行计划无法完成拓扑排序");
        plan.diagnostics.append(ValidationIssue{IssueCode::InvalidCycle,
                                                QStringLiteral("compile"),
                                                QStringLiteral("拓扑排序未完成")});
        return plan;
    }

    for (const auto &uid : order) {
        const GraphNode *n = node(doc, uid);
        if (!n) continue;
        PlanNode p;
        p.uid = n->uid;
        p.typeId = n->typeId;
        p.moduleId = n->moduleId;
        p.enabled = n->enabled;
        p.params = n->params;
        p.inputBindings = n->inputBindings;
        plan.nodes.append(p);
    }
    plan.bindings = allBindings;
    return plan;
}

inline bool validatePlan(const ExecutionPlan &plan, QString *error = nullptr)
{
    if (plan.planVersion != 1) {
        if (error) *error = QStringLiteral("不支持的执行计划版本");
        return false;
    }
    if (!plan.diagnostics.isEmpty()) {
        if (error) *error = plan.diagnostics.first().message;
        return false;
    }
    if (plan.nodes.isEmpty()) {
        if (error) *error = QStringLiteral("执行计划没有节点");
        return false;
    }
    QSet<NodeUid> uids;
    for (const auto &n : plan.nodes) {
        if (n.uid.isEmpty() || n.typeId.isEmpty()) {
            if (error) *error = QStringLiteral("执行计划节点缺少 uid 或类型 ID");
            return false;
        }
        if (uids.contains(n.uid)) {
            if (error) *error = QStringLiteral("执行计划节点 uid 重复");
            return false;
        }
        uids.insert(n.uid);
    }
    for (const auto &b : plan.bindings) {
        if (b.fromPort < 0 || b.toPort < 0 || !uids.contains(b.from) || !uids.contains(b.to)
            || b.from == b.to) {
            if (error) *error = QStringLiteral("执行计划端口绑定无效");
            return false;
        }
        if (planNodeIndex(plan, b.from) >= planNodeIndex(plan, b.to)) {
            if (error) *error = QStringLiteral("执行计划端口绑定违反依赖顺序");
            return false;
        }
    }
    return true;
}

inline QJsonObject toJson(const ExecutionPlan &plan)
{
    QJsonObject root;
    root[QStringLiteral("planVersion")] = plan.planVersion;
    root[QStringLiteral("flowName")] = plan.flowName;
    root[QStringLiteral("graphDigest")] = QString::fromLatin1(plan.graphDigest.toHex());
    QJsonArray nodes;
    for (const auto &n : plan.nodes) {
        nodes.append(QJsonObject{{QStringLiteral("uid"), n.uid},
                                 {QStringLiteral("typeId"), n.typeId},
                                 {QStringLiteral("moduleId"), n.moduleId},
                                 {QStringLiteral("enabled"), n.enabled},
                                 {QStringLiteral("params"), n.params},
                                 {QStringLiteral("inputBindings"), n.inputBindings}});
    }
    root[QStringLiteral("nodes")] = nodes;
    QJsonArray bindings;
    for (const auto &b : plan.bindings) {
        bindings.append(QJsonObject{{QStringLiteral("from"), b.from},
                                    {QStringLiteral("fromPort"), b.fromPort},
                                    {QStringLiteral("to"), b.to},
                                    {QStringLiteral("toPort"), b.toPort},
                                    {QStringLiteral("logicalSlot"), b.logicalSlot}});
    }
    root[QStringLiteral("bindings")] = bindings;
    return root;
}

}   // namespace vfp::domain
