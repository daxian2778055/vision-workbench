#pragma once

#include <QObject>
#include <QString>
#include <QElapsedTimer>
#include <QIcon>
#include <QPointer>
#include <functional>

#include "FlowExecutor.h"   // ExecutionState / FlowMode

class QStatusBar;
class QLabel;
class QAction;
class QToolButton;

/// 执行状态显示与执行按钮态（从 MainWindow 抽出）。
///
/// 职责：
///   - 状态栏三项常驻信息：运行状态 / 本次耗时 / 触发计数，及其全部更新规则；
///   - 「开始执行 / 暂停·继续 / 停止执行 / 单次执行」按钮可用态（运行控制与流程模式解耦，
///     对齐 VisionMaster：任何模式都能开始；暂停中可继续或停止）；
///   - 与 FlowExecutor 四个状态信号一一对应的状态机（onStarted/Stopped/Finished/Error）。
///
/// 执行器与控件通过注入获得（setExecutorProvider / setControls），不反向依赖 MainWindow；
/// 无控件/无执行器时只跑状态机（可单测：构造只需一个 QStatusBar）。
class ExecutionStatusController : public QObject
{
    Q_OBJECT
public:
    explicit ExecutionStatusController(QStatusBar *statusBar, QObject *parent = nullptr);

    /// 注入受控控件（允许为空：无界面环境下只跑状态机）。pauseBtn 为「暂停/继续」切换按钮。
    void setControls(QAction *startAction, QAction *stopAction, QToolButton *singleShotBtn,
                     QToolButton *pauseBtn = nullptr);
    /// 注入「暂停 / 继续」两枚图标：工具条图标化后按钮只显示图标，
    /// 两态切换必须换图标（文字仍同步更新，仅供 tooltip/无障碍读取）。
    void setPauseIcons(const QIcon &pauseIcon, const QIcon &resumeIcon);
    /// 注入"当前激活执行器"取值函数（按钮态与连续模式判定用）
    void setExecutorProvider(std::function<FlowExecutor *()> provider)
    { m_executorProvider = std::move(provider); }

    /// 按执行状态刷新按钮可用态（Stopped：软触发才可开始；Running：可停止）
    void updateButtons(ExecutionState state);

    // 状态机（与 FlowExecutor 信号一一对应；调用方负责刷新 MVS 像素格式/编辑锁等窗口级动作）
    /// sessionGeneration=0 表示旧手工调用/无身份事件，保持兼容；非 0 且不等于
    /// 当前执行器会话时，事件来自上一次启动，必须忽略。
    void onStarted(quint64 sessionGeneration = 0);
    void onStopped(quint64 sessionGeneration = 0);
    void onFinished(quint64 sessionGeneration = 0);
    /// worker 退出后的最终收尾：不增加轮次触发计数。
    void onSessionEnded(quint64 sessionGeneration = 0);
    void onError(const QString &error, quint64 sessionGeneration = 0);
    /// P3d：执行器收尾超时、已放弃强杀 ⇒ 可观测终态（四个运行控制按钮全部禁用；
    /// **不**解锁图——工作线程可能仍在跑）。
    void onAbandoned(const QString &reason);
    /// 暂停请求已受理（当前节点可能仍在跑）/ 真停稳 / 已继续
    /// —— 与 FlowExecutor 的 executionPaused / executionParked / executionResumed 一一对应
    void onPaused(quint64 sessionGeneration = 0);
    void onParked(quint64 sessionGeneration = 0);
    void onResumed(quint64 sessionGeneration = 0);
    bool acceptsSession(quint64 sessionGeneration) const;

    // 供诊断/测试
    QString stateText() const;
    int triggerCount() const { return static_cast<int>(m_triggerCount); }
    qint64 lastRunMs() const { return m_lastRunMs; }

private:
    QStatusBar *m_statusBar;
    QLabel *m_stateLabel = nullptr;
    QLabel *m_timeLabel = nullptr;
    QLabel *m_triggerLabel = nullptr;
    QAction *m_startAction = nullptr;
    QAction *m_stopAction = nullptr;
    QToolButton *m_singleShotBtn = nullptr;
    QToolButton *m_pauseBtn = nullptr;
    QIcon m_pauseIcon;   ///< 运行中显示（暂停）
    QIcon m_resumeIcon;  ///< 暂停中显示（继续）
    std::function<FlowExecutor *()> m_executorProvider;
    QElapsedTimer m_runTimer;
    qint64 m_lastRunMs = 0;
    quint64 m_triggerCount = 0;
    /// 同一轮里 executionError 先于 executionFinished 到达；finished 不得把错误态覆盖成
    /// 「执行完成/空闲」。该标记在下一个 onStarted 或一次 finished 后清除。
    bool m_errorPending = false;
    /// 已收到 executionAbandoned 的粘滞终态。切换到另一个执行器时由 updateButtons 清除；
    /// 旧执行器晚到的 finished/paused 等排队信号不得把按钮重新启用。
    bool m_abandoned = false;
    // QPointer：旧执行器销毁后自动落空，防止新对象复用同一地址时误继承 abandoned。
    QPointer<FlowExecutor> m_observedExecutor;
};
