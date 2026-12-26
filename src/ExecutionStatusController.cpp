#include "ExecutionStatusController.h"

#include <QStatusBar>
#include <QLabel>
#include <QAction>
#include <QToolButton>

ExecutionStatusController::ExecutionStatusController(QStatusBar *statusBar, QObject *parent)
    : QObject(parent)
    , m_statusBar(statusBar)
{
    if (!m_statusBar)
        return;
    const QString statusStyle =
        "QLabel {"
        "  color: #c8c8c8; font-size: 12px;"
        "  padding: 2px 10px; border-right: 1px solid #3a3a4a;"
        "}";
    auto makeStatusLabel = [&](const QString &text) {
        auto *lbl = new QLabel(text, m_statusBar);
        lbl->setStyleSheet(statusStyle);
        m_statusBar->addPermanentWidget(lbl);
        return lbl;
    };
    m_stateLabel = makeStatusLabel(QStringLiteral("状态: 空闲"));
    m_timeLabel = makeStatusLabel(QStringLiteral("耗时: --"));
    m_triggerLabel = makeStatusLabel(QStringLiteral("触发: 0"));
}

void ExecutionStatusController::setControls(QAction *startAction, QAction *stopAction,
                                            QToolButton *singleShotBtn, QToolButton *pauseBtn)
{
    m_startAction = startAction;
    m_stopAction = stopAction;
    m_singleShotBtn = singleShotBtn;
    m_pauseBtn = pauseBtn;
}

void ExecutionStatusController::setPauseIcons(const QIcon &pauseIcon, const QIcon &resumeIcon)
{
    m_pauseIcon = pauseIcon;
    m_resumeIcon = resumeIcon;
    if (m_pauseBtn)
        m_pauseBtn->setIcon(m_pauseIcon);
}

void ExecutionStatusController::updateButtons(ExecutionState state)
{
    FlowExecutor *ex = m_executorProvider ? m_executorProvider() : nullptr;
    if (ex != m_observedExecutor) {
        // 切换流程/工程是新的控制上下文：旧执行器的 abandoned 不能永久禁用新流程。
        m_observedExecutor = ex;
        m_abandoned = ex && ex->isAbandoned();
    } else if (ex && ex->isAbandoned()) {
        m_abandoned = true;
    }
    const FlowMode mode = ex ? ex->getFlowMode() : FlowMode::SoftwareTrigger;
    if (m_abandoned) {
        if (m_startAction) m_startAction->setEnabled(false);
        if (m_singleShotBtn) m_singleShotBtn->setEnabled(false);
        if (m_stopAction) m_stopAction->setEnabled(false);
        if (m_pauseBtn) m_pauseBtn->setEnabled(false);
        return;
    }
    const bool running = (state == ExecutionState::Running);
    const bool paused = (state == ExecutionState::Paused);

    // 运行控制与流程模式解耦（对齐 VisionMaster 的操作逻辑）：
    //  · 开始执行：只要没在跑就可点（任何模式）；暂停中也可点，语义=继续 → 不留"点了没反应"的死按钮；
    //  · 暂停/继续：运行中显示「暂停」，暂停中显示「继续」；
    //  · 停止执行：运行中与暂停中都可点（暂停中停止要能生效）；
    //  · 单次执行：语义是"以软触发跑一次"，保持仅软触发且未运行时可用。
    // 旧规则（仅 Stop/Running 两态、且只有软触发才启用开始）在连续/硬触发模式下把"开始"永久禁用了，
    // 加上 Idle/Paused 落入 default 分支不刷新按钮态 → 停止后再也无法启动。
    if (m_startAction) m_startAction->setEnabled(!running);
    if (m_singleShotBtn) m_singleShotBtn->setEnabled(!running && !paused && mode == FlowMode::SoftwareTrigger);
    if (m_stopAction) m_stopAction->setEnabled(running || paused);
    if (m_pauseBtn) {
        m_pauseBtn->setEnabled(running || paused);
        m_pauseBtn->setText(paused ? tr("继续") : tr("暂停"));
        m_pauseBtn->setToolTip(paused ? tr("继续执行（不清输入缓存）")
                                      : tr("暂停当前流程（不清输入缓存，再按继续）"));
        // 工具条图标化后按钮不再显示文字：两态必须换图标，否则「继续」仍是暂停符号
        if (paused && !m_resumeIcon.isNull())
            m_pauseBtn->setIcon(m_resumeIcon);
        else if (!paused && !m_pauseIcon.isNull())
            m_pauseBtn->setIcon(m_pauseIcon);
    }
}

bool ExecutionStatusController::acceptsSession(quint64 sessionGeneration) const
{
    if (sessionGeneration == 0)
        return true;   // 旧手工信号/未接入会话的测试调用保持原行为。
    FlowExecutor *ex = m_executorProvider ? m_executorProvider() : nullptr;
    return ex && ex->sessionGeneration() == sessionGeneration;
}

void ExecutionStatusController::onStarted(quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    if (m_abandoned) {
        updateButtons(ExecutionState::Error);
        return;   // 晚到/伪造的启动信号不得清除放弃终态
    }
    m_errorPending = false;   // 新的一轮开始，清掉上一轮的粘滞错误
    if (m_statusBar) m_statusBar->showMessage(tr("执行开始"));
    m_runTimer.start();
    if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 运行中"));
    updateButtons(ExecutionState::Running);
}

void ExecutionStatusController::onStopped(quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    if (m_abandoned)
        return;   // 晚到的普通停止信号不得覆盖不可恢复终态
    if (m_statusBar) m_statusBar->showMessage(tr("执行停止"));
    if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 已停止"));
    if (m_timeLabel && m_runTimer.isValid()) {
        m_lastRunMs = m_runTimer.elapsed();
        m_timeLabel->setText(QStringLiteral("耗时: %1 ms").arg(m_lastRunMs));
    }
    updateButtons(ExecutionState::Stopped);
}

void ExecutionStatusController::onFinished(quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    if (m_abandoned) {
        // abandoned 后 worker 仍会发 executionFinished；不得按普通完成恢复按钮或覆盖状态。
        updateButtons(ExecutionState::Error);
        return;
    }
    // 连续/硬触发：轮次结束后 worker 仍保持 Running 并进入下一轮。
    // 连续模式不会每轮重发 executionStarted，若这里按 Stopped 刷新按钮，
    // 第一轮结束后「停止/暂停」会被关掉，循环还在跑却停不下来。
    FlowExecutor *ex = m_executorProvider ? m_executorProvider() : nullptr;
    const FlowMode currentMode = ex ? ex->getFlowMode() : FlowMode::SoftwareTrigger;
    const bool looping = (currentMode == FlowMode::Continuous
                          || currentMode == FlowMode::HardwareTrigger);
    const bool stillRunning = ex && ex->getState() == ExecutionState::Running;
    if (looping && stillRunning) {
        if (m_statusBar) {
            m_statusBar->showMessage(currentMode == FlowMode::Continuous
                                         ? tr("连续运行中...")
                                         : tr("执行开始"));
        }
        if (m_stateLabel && !m_errorPending)
            m_stateLabel->setText(QStringLiteral("状态: 运行中"));
        updateButtons(ExecutionState::Running);
    } else if (m_errorPending) {
        // J 复核：本轮已先发过 executionError，finished 不得把「错误」覆盖成
        // 「执行完成/空闲」——操作员只看到瞬时错误就被完成吞掉，无法发现失败轮。
        updateButtons(ExecutionState::Stopped);
    } else {
        if (m_statusBar) m_statusBar->showMessage(tr("执行完成"));
        if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 空闲"));
        updateButtons(ExecutionState::Stopped);
    }
    m_errorPending = false;

    // 每次流程完整执行一轮：触发计数 +1 并刷新耗时
    ++m_triggerCount;
    if (m_triggerLabel)
        m_triggerLabel->setText(QStringLiteral("触发: %1").arg(m_triggerCount));
    if (m_timeLabel && m_runTimer.isValid()) {
        m_lastRunMs = m_runTimer.elapsed();
        m_timeLabel->setText(QStringLiteral("耗时: %1 ms").arg(m_lastRunMs));
    }
}

void ExecutionStatusController::onSessionEnded(quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    // worker 已退出：只兜底刷新按钮，不增加轮次计数，也不覆盖最近一次 finished/error
    // 已给出的“空闲/错误”文案。手动停止路径的 executionStopped 已负责“已停止”和耗时结算。
    if (m_abandoned) {
        updateButtons(ExecutionState::Error);
        return;
    }
    // 连续模式切走或轮末停止时，worker 可能只发 sessionEnded、不发 executionStopped。
    // 若状态行仍停在“运行中/暂停”，必须按执行器实态收口，否则界面会一直显示还在跑。
    FlowExecutor *ex = m_executorProvider ? m_executorProvider() : nullptr;
    const ExecutionState live = ex ? ex->getState() : ExecutionState::Stopped;
    const QString label = stateText();
    const bool staleRunning = label.contains(QStringLiteral("运行中"))
        || label.contains(QStringLiteral("暂停"));
    if (staleRunning && live != ExecutionState::Running && live != ExecutionState::Paused) {
        if (m_stateLabel) {
            m_stateLabel->setText(live == ExecutionState::Idle
                                      ? QStringLiteral("状态: 空闲")
                                      : QStringLiteral("状态: 已停止"));
        }
        if (m_timeLabel && m_runTimer.isValid()) {
            m_lastRunMs = m_runTimer.elapsed();
            m_timeLabel->setText(QStringLiteral("耗时: %1 ms").arg(m_lastRunMs));
        }
    }
    updateButtons(live == ExecutionState::Running || live == ExecutionState::Paused
                      ? live
                      : ExecutionState::Stopped);
}

void ExecutionStatusController::onError(const QString &error, quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    if (m_abandoned)
        return;   // abandoned 后轮末发送/落库错误仍可能到达，状态行保持“已放弃”
    m_errorPending = true;
    if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 错误"));
    if (m_statusBar) m_statusBar->showMessage(tr("执行错误: %1").arg(error));
    // 不再弹模态框：连续模式下错误可能每轮出现，模态框嵌套事件循环会把界面
    // 变成"点不完的确认框"（生产现场不可接受）。错误改为状态栏 + 调用方日志留痕。
}

void ExecutionStatusController::onAbandoned(const QString &reason)
{
    m_abandoned = true;
    if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 已放弃（线程未退出）"));
    if (m_statusBar) m_statusBar->showMessage(tr("执行器已放弃强杀: %1").arg(reason));
    // 终态：运行控制全部禁用（不再给出「可开始」的误导）；图编辑锁由窗口侧按
    // allowsGraphEditing 保持锁定，本控制器不碰图。
    if (m_startAction) m_startAction->setEnabled(false);
    if (m_stopAction) m_stopAction->setEnabled(false);
    if (m_singleShotBtn) m_singleShotBtn->setEnabled(false);
    if (m_pauseBtn) m_pauseBtn->setEnabled(false);
}

void ExecutionStatusController::onPaused(quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    if (m_abandoned)
        return;
    // 暂停请求已受理：当前节点可能仍在跑（"已暂停"由 onParked 在 worker 真停稳后给出）
    if (m_statusBar) m_statusBar->showMessage(tr("已请求暂停（等当前节点跑完）"));
    if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 暂停中…"));
    updateButtons(ExecutionState::Paused);
}

void ExecutionStatusController::onParked(quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    if (m_abandoned)
        return;
    if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 已暂停"));
    if (m_statusBar) m_statusBar->showMessage(tr("已暂停"));
}

void ExecutionStatusController::onResumed(quint64 sessionGeneration)
{
    if (!acceptsSession(sessionGeneration))
        return;
    if (m_abandoned)
        return;
    if (m_stateLabel) m_stateLabel->setText(QStringLiteral("状态: 运行中"));
    if (m_statusBar) m_statusBar->showMessage(tr("已继续"));
    updateButtons(ExecutionState::Running);
}

QString ExecutionStatusController::stateText() const
{
    return m_stateLabel ? m_stateLabel->text() : QString();
}
