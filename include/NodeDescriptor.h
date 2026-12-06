#pragma once

#include "ParamSpec.h"
#include "NodeResultFields.h"
#include "PortDataType.h"

#include <QVector>
#include <QString>

enum class NodeExecutionThread {
    Unspecified,
    WorkerThread,
    GuiThread,
};

struct NodePortDescriptor {
    enum class Direction {
        Input,
        Output,
    };

    QString name;
    PortDataType type = PortDataType::Any;
    Direction direction = Direction::Input;
};

struct NodeDescriptor {
    QString id;
    QString displayName;
    int category = 1;
    ParamSpecList params;
    QVector<NodeResultField> results;
    QVector<NodePortDescriptor> ports;
    /// 画布输入端口数 / 输出端口数（不含聚合的逻辑子输出）/ 逻辑输入槽数。
    int inputPortCount = 0;
    int outputPortCount = 0;
    int inputSlotCount = 0;
    NodeExecutionThread executionThread = NodeExecutionThread::Unspecified;
};
