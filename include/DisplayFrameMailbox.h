#pragma once

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QVector>

#include "ImageFrame.h"

class NodeBase;
class FlowExecutor;

/// WS-22：界面收图的“最新一帧”信箱（每个画面/节点只保留最新一帧）。
///
/// 执行线程每轮对出图节点发出 imageReady / imageAvailable；MainWindow 以直连方式把帧投进
/// 本信箱（不把 ImageFrame 排进 GUI 事件队列），同一节点同一类别只保留最新一帧（旧帧立即
/// 释放），并只向 GUI 线程排一次合并唤醒。界面线程卡住时，信箱里每个节点最多一帧，内存不
/// 随轮数增长；界面恢复后取走各节点的最新帧。
class DisplayFrameMailbox : public QObject
{
    Q_OBJECT
public:
    struct Frame {
        QPointer<FlowExecutor> executor;
        QPointer<NodeBase> node;
        ImageFrame image;
        quint64 generation = 0;
        bool ready = false;   ///< true = 末端节点（imageReady），false = 任意出图节点（imageAvailable）
    };

    explicit DisplayFrameMailbox(QObject *parent = nullptr);

    /// 任意线程：投递一帧；同一节点同一类别只保留最新一帧（旧帧立即释放）。
    void post(const QPointer<FlowExecutor> &executor, const QPointer<NodeBase> &node,
              const ImageFrame &image, quint64 generation, bool ready);
    /// GUI 线程：取走全部待显示帧并清空信箱（先末端帧，后任意节点帧）。
    QVector<Frame> takeAll();
    /// 当前待显示帧数（诊断/测试用）。
    int pendingCount() const;
    /// 被新帧覆盖（合并）的帧数（诊断/测试用）。
    quint64 replacedCount() const;

signals:
    /// GUI 线程：信箱由空变为非空时发出一次（合并唤醒；MainWindow 以排队连接处理）。
    void framesPending();

private:
    mutable QMutex m_mutex;
    QHash<quintptr, Frame> m_ready;
    QHash<quintptr, Frame> m_available;
    quint64 m_replaced = 0;
    bool m_wakeScheduled = false;
};
