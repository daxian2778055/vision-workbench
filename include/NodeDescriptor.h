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
    NodeExecutionThread executionThread = NodeExecutionThread::Unspecified;
};
