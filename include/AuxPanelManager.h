#pragma once

#include <QObject>
#include <QString>
#include <QHash>
#include <functional>

class QMainWindow;
class QDialog;
class QDockWidget;
class ResultTablePanel;
class VariablePanel;
class PerformancePanel;
class OutputDataViewer;

/// 辅助面板/辅助窗口管理（从 MainWindow 抽出）。
///
/// 负责四类懒创建停靠面板：结果表 / 变量 / 性能统计 / 输出数据——
/// 创建、显示、显隐持久化（经 PanelVisibilityStore，键名契约不变）；
/// 以及「非模态辅助窗口」的统一打开逻辑（同 key 复用，关闭即销毁）。
///
/// 数据喂给由 MainWindow 的访问器完成：只有面板已创建（= 用户打开过）才喂，
/// 未创建时访问器返回 nullptr，行为与历史一致（"没打开就不喂"）。
class AuxPanelManager : public QObject
{
    Q_OBJECT
public:
    explicit AuxPanelManager(QMainWindow *mainWindow, QObject *parent = nullptr);

    /// 打开并前置（懒创建）。key: resultTable / variable / performance / outputData
    void open(const QString &key);

    /// 已创建的面板指针；未创建返回 nullptr
    ResultTablePanel *resultTablePanel() const { return m_resultTablePanel; }
    /// 结果表停靠面板（未创建返回 nullptr）；用于选中模块时自动前置（P1-2）
    QDockWidget *resultTableDock() const { return m_resultTableDock; }
    QDockWidget *variableDock() const { return m_variableDock; }
    QDockWidget *performanceDock() const { return m_performanceDock; }
    QDockWidget *outputDataDock() const { return m_outputViewerDock; }
    VariablePanel *variablePanel() const { return m_variablePanel; }
    PerformancePanel *performancePanel() const { return m_performancePanel; }
    OutputDataViewer *outputDataViewer() const { return m_outputDataViewer; }

    /// 记录当前显隐 / 按上次记录恢复（QSettings，经 PanelVisibilityStore）
    void saveVisibility() const;
    void restoreVisibility();

    /// 启动恢复主窗口几何前先创建全部辅助 dock：QMainWindow::restoreState 只能匹配
    /// 当时已存在且带 objectName 的 dock，否则用户拖过的几何/浮窗态必然丢失。
    void createAllDocks();

    /// 非模态打开辅助窗口：已开着就前置激活（不重复开），关闭后自动销毁。
    /// onShown 在新建与复用两条路径上都会调用，供同键多入口的对话框按入口切页。
    void showDialog(const QString &key, const std::function<QDialog *()> &create,
                    const std::function<void(QDialog *)> &onShown = {});
    /// 权限降级/注销时真销毁缓存的辅助窗（含用户管理/配方等写能力窗口），
    /// 只置灰菜单不够——已打开的非模态窗仍可继续写入。
    void closeAllDialogs();

private:
    void createResultTableIfNeeded();
    void createVariableIfNeeded();
    void createPerformanceIfNeeded();
    void createOutputDataIfNeeded();

    QMainWindow *m_mainWindow;
    ResultTablePanel *m_resultTablePanel = nullptr;
    QDockWidget *m_resultTableDock = nullptr;
    VariablePanel *m_variablePanel = nullptr;
    QDockWidget *m_variableDock = nullptr;
    PerformancePanel *m_performancePanel = nullptr;
    QDockWidget *m_performanceDock = nullptr;
    OutputDataViewer *m_outputDataViewer = nullptr;
    QDockWidget *m_outputViewerDock = nullptr;
    QHash<QString, QDialog *> m_auxDialogs;
};
