#pragma once

#include "ExecutionPlan.h"
#include "NodeDescriptor.h"
#include "NodeRegistry.h"

#include <QHash>
#include <memory>

/// OP-020/OP-024 共用的计划校验入口：注册表是端口数量与类型 ID 的唯一来源。
/// describeById 每次都会构造并 init() 一个临时节点，因此一次校验内按 typeId 复用描述；
/// 计划模式每轮都会编译一次，不能按端口重复查询。
namespace vfp::domain {

/// 需要按 uid 查类型时使用；doc 的生命周期必须覆盖本次 validate/compile 调用。
inline ValidateConfig makeRegistryValidateConfig(const GraphDocument &doc)
{
    // 缓存在本次校验的 ValidateConfig 生命周期内共享（lambda 按值持有 shared_ptr），
    // 不跨调用保留，避免注册表热更新后读到旧描述。
    auto descriptors = std::make_shared<QHash<QString, NodeDescriptor>>();
    const auto describe = [descriptors](const QString &typeId) -> NodeDescriptor {
        auto it = descriptors->find(typeId);
        if (it == descriptors->end())
            it = descriptors->insert(typeId, NodeRegistry::instance().describeById(typeId));
        return it.value();
    };

    ValidateConfig config;
    config.isKnownTypeId = [](const QString &typeId) {
        return NodeRegistry::instance().findById(typeId) != nullptr;
    };
    config.portCount = [&doc, describe](const NodeUid &uid, bool isOutput) {
        const GraphNode *graphNode = node(doc, uid);
        if (!graphNode) return 0;
        const NodeDescriptor descriptor = describe(graphNode->typeId);
        if (descriptor.id.isEmpty()) return -1;   // 无法取得契约，不能伪装成“0 个端口”
        const int count = isOutput ? descriptor.outputPortCount
                                   : descriptor.inputPortCount + descriptor.inputSlotCount;
        // 0 是合法端口数（例如纯数据输出节点没有画布输入），不能用 -1 代替。
        return count;
    };
    config.visualInputCount = [&doc, describe](const NodeUid &uid) {
        const GraphNode *graphNode = node(doc, uid);
        if (!graphNode) return 0;
        const NodeDescriptor descriptor = describe(graphNode->typeId);
        if (descriptor.id.isEmpty()) return -1;   // 与 portCount 同一失败口径
        return descriptor.inputPortCount;
    };
    return config;
}

}   // namespace vfp::domain
