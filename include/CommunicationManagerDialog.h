#pragma once

#include <QDialog>
#include <QShowEvent>
#include <QListWidget>
#include <QStackedWidget>
#include <QTableWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QAbstractButton>
#include <QPointer>
#include <QLabel>
#include <QGroupBox>
#include <QPlainTextEdit>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QPoint>

class QMouseEvent;
class QMoveEvent;
class QResizeEvent;
struct CommDeviceInfo;

class CommMonitorPane;
class RegisterSpaceBar;  // 设备管理页右下内嵌的收发数据区（官方 5.2 形态）
class ModbusNode; // 前向声明
class GlobalTriggerDialog; // 触发配置页内嵌（全局触发）

/// 通信管理对话框 — 左侧导航 + 堆叠页（VM 5.2 官方六项）：
/// 设备管理（含控制器列表）/ 接收事件 / 发送事件 / 触发配置（全局触发）/
/// 响应配置（方案加载·流程控制·相机响应）/ 心跳管理。
/// 收发监视不占导航项：官方形态的收发数据区已内嵌在设备管理页右下（CommMonitorPane）；
/// 独立的 CommMonitorDialog 保留为带设备统计的增强视图，主菜单入口仍可用。
class CommunicationManagerDialog : public QDialog
{
    Q_OBJECT
public:
    explicit CommunicationManagerDialog(QWidget *parent = nullptr);
    ~CommunicationManagerDialog() override;

    /// 响应配置页「应用」：把控件值写成 CommunicationManager::responseConfig()（随方案保存）。
    /// 修改任一控件自动调用；回归测试按名直接驱动。
    void applyResponseConfig();

    /// 左侧导航目标页（0 设备管理 / 1 接收事件 / 2 发送事件 / 3 触发配置 /
    /// 4 响应配置 / 5 心跳）。菜单四入口共用本对话框，必须按入口停到对应页。
    void setCurrentPage(int page);

    /// OP-083：与 CommunicationManager::configWriteRefusalReason 同口径的只读判据。
    static QString writeRefusalReason();

protected:
    /// 无边框顶栏拖动（VM 4.4 形态：自定义深灰标题栏，没有系统标题栏可拖）
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    QSize minimumSizeHint() const override;

private slots:
    // 设备管理 Tab
    void onAddDevice();
    void onRemoveDevice();
    void onToggleConnection(int row);
    void refreshDeviceTable();
    void onConfigDevice();
    void onReadRegisters();
    /// gtd 导入/导出（VM 5.2：窗口右上角图标，整包通信配置）
    void onExportGtd();
    void onImportGtd();
    /// 无模态入口（供按钮与回归测试直接驱动）；失败经 QMessageBox 上报
    bool exportGtdTo(const QString &path);
    bool importGtdFrom(const QString &path);

    // VM 5.2.1 右键菜单（设备/控制器/接收事件/发送事件四张表：重命名 + 删除）
    void onDeviceContextMenu(const QPoint &pos);
    void onControllerContextMenu(const QPoint &pos);
    void onReceiveEventContextMenu(const QPoint &pos);
    void onSendEventContextMenu(const QPoint &pos);
    /// 无模态应用入口（供右键菜单与回归测试直接驱动）；失败弹提示并返回 false
    bool applyDeviceRename(const QString &oldName, const QString &newName);
    bool applyReceiveEventRename(const QString &oldId, const QString &newId);
    bool applySendEventRename(const QString &oldId, const QString &newId);

    // 接收事件 Tab
    void onAddReceiveEvent();
    void onRemoveReceiveEvent();
    void onEditReceiveEvent();
    void refreshReceiveEventTable();

    // 发送事件 Tab
    void onAddSendEvent();
    void onRemoveSendEvent();
    void onEditSendEvent();
    void refreshSendEventTable();

    // 心跳 Tab
    void onAddHeartbeat();
    void onRemoveHeartbeat();
    void refreshHeartbeatTable();

private:
    /// 配置变更后重建设备节点：失败时用原配置回滚并明确报错，避免"删了旧、建不出新"丢设备
    bool rebuildDeviceWithConfig(const QString &name, const QString &type,
                                 const QJsonObject &newConfig, const QJsonObject &oldConfig,
                                 bool wasConnected);
    void setupUI();
    /// OP-083：只读态提示 + 写控件禁用，随登录角色/写闸实时刷新
    void refreshWriteAccess();
    /// 打开时收进屏幕/主窗可用区，避免 980×838 在 1366×768 上超出
    void clampToAvailableScreen();
    void setupDeviceTab(QStackedWidget *stack);
    /// 控制器列表并进设备管理页（官方：控制器列表在设备管理内）；由设备数据派生
    void buildControllerSection(QVBoxLayout *into);
    void setupReceiveEventTab(QStackedWidget *stack);
    void setupSendEventTab(QStackedWidget *stack);
    /// 触发配置页：内嵌既有 GlobalTriggerDialog（全局触发）
    void setupTriggerTab(QStackedWidget *stack);
    /// 响应配置页（VM 5.2.5）：方案加载 / 流程控制 / 相机响应
    void setupResponseTab(QStackedWidget *stack);
    void setupHeartbeatTab(QStackedWidget *stack);
    /// 控制器列表由设备数据派生（独立控制器模型尚未接入）；表未建时安全返回
    void refreshControllerTable();
    /// 响应配置页设备下拉按当前设备表重建（保留已选设备）
    void refreshResponseDeviceCombos();
    /// 响应配置页回显（导入 gtd 后也走这里）
    void loadResponseConfigToUi();
    /// 设备管理页右侧「通信参数」摘要（随选中行刷新）+ 回显内联编辑表单
    void updateParamSummary();
    /// 内联表单改动 → 立即写回 CommunicationManager::updateDeviceConfig
    void applyInlineParamChange();
 /// P1 复核：设备类型 → IP/端口键的共用映射（回显与写回必须同口径，否则切开关会把
 /// 非 TCP 设备的真实地址覆盖成 127.0.0.1:502）。串口返回空键（无 IP/端口字段）。
 static QString inlineIpKey(const QString &type);
 static QString inlinePortKey(const QString &type);
    /// 选中变化时把设备配置灌进内联表单（阻断信号，避免回显触发写回）
    void syncInlineParamsFromSelection(const CommDeviceInfo &info);
    /// VM4.4 截图 4：地址空间只在寄存器类协议（Modbus/PLC/FINS）下出现
    void applyRegisterSpaceVisibility(const QString &deviceType);
    /// 把 config["registers"] 灌进 7 列配置表并刷新矩阵
    void loadRegistersIntoSpace(const QJsonObject &config);
    /// 把当前 7 列寄存器表写回选中设备的 config["registers"]（防"改了就丢"）
    void persistRegistersFromSpace();
    /// 10 列矩阵预览：列 0-9、行首地址按配置表最小地址对齐，已配置地址着橙色
    void refreshAddressGrid();
    /// 回显/导入期间禁止 persist 反写，避免把空表覆盖原配置
    bool m_loadingRegisters = false;

    /// gtd 导入时被触发前缀歧义闸拒收的条目（按钮入口据此提示；测试可直读）
    QStringList m_gtdImportRejected;
    /// 合并式异步刷新设备表：deviceConnected/deviceDisconnected 只挂起一次重建，
    /// 等当前调用栈展开后再执行（避免在 openDevice/closeDevice 栈内同步重建导致的悬空指针）
    void scheduleDeviceTableRefresh();
    /// 右键菜单公共件：重命名/删除两个动作（objectName 供测试定位）；
    /// 返回 0=未选/取消，1=重命名，2=删除（不返回 QAction 指针：菜单出栈即销毁）
    int execRowContextMenu(QTableWidget *table, const QPoint &pos);
    /// 弹输入框收集新名并应用；取消返回 false
    bool promptAndApplyDeviceRename(const QString &oldName);
    bool promptAndApplyReceiveEventRename(const QString &oldId);
    bool promptAndApplySendEventRename(const QString &oldId);
    /// 在设备表中按名选中行（控制器页的删除/重命名复用设备页入口）
    void selectDeviceRowByName(const QString &name);

    // 左侧导航 + 右侧页栈
    QListWidget *m_navList = nullptr;
    QStackedWidget *m_pageStack = nullptr;

    // Device tab
    QTableWidget *m_deviceTable;

    // 控制器列表（并进设备管理页；由通信设备派生）
    QTableWidget *m_controllerTable = nullptr;

    // 设备管理页右侧「通信参数」（VM 布局：左卡片列表 + 右内联可编辑参数）
    QLabel *m_paramSummary = nullptr;   // 保留：既有回归按 commParamSummary 定位，现作状态行
    QLabel *m_readOnlyHint = nullptr;   // objectName = commReadOnlyHint
    QWidget *m_paramForm = nullptr;     // objectName = commParamForm
    QLineEdit *m_ipEdits[4] = { nullptr, nullptr, nullptr, nullptr };
    QSpinBox *m_inlinePort = nullptr;
    QAbstractButton *m_inlineDataUpload = nullptr;
    QAbstractButton *m_inlineAutoReconnect = nullptr;
    QAbstractButton *m_inlineRxTerm = nullptr;
    /// 回显期间的守卫：true 时 applyInlineParamChange 直接返回，避免自触发写回
    bool m_inlineLoading = false;
    /// 最近一次成功回显的设备名：切换设备时即便焦点还在内联控件上，也必须回显新设备参数
    QString m_lastEchoedDevice;

    // VM4.4 截图 4「地址空间」：工具条 + 10 列矩阵预览 + 7 列寄存器配置表
    QWidget *m_registerSpace = nullptr;        // objectName commRegisterSpace
    QTableWidget *m_registerTable = nullptr;   // RegisterSpaceBar 操作的数据表
    QTableWidget *m_addressGrid = nullptr;     // 只读矩阵预览
    RegisterSpaceBar *m_spaceBar = nullptr;

    // VM 形态自定义顶栏
    QWidget *m_titleBar = nullptr;
    QPoint m_dragPos;
    /// 右侧下方的收发数据区（Tab 收/发 + Hex + 清空 + 手动发送）
    CommMonitorPane *m_monitorPane = nullptr;
    QPushButton *m_exportGtdBtn = nullptr;
    QPushButton *m_importGtdBtn = nullptr;

    // 触发配置页（内嵌全局触发对话框）
    // P10：QPointer 兜底——布局托管虽在，外部销毁路径无归零时也不悬垂
    QPointer<GlobalTriggerDialog> m_triggerDialog;

    // 响应配置页（VM 5.2.5）
    QCheckBox *m_respSchemeEnable = nullptr;
    QComboBox *m_respSchemeDevice = nullptr;
    QSpinBox *m_respSchemeDelay = nullptr;
    QComboBox *m_respSchemeTerm = nullptr;
    QLineEdit *m_respSchemeContent = nullptr;
    QCheckBox *m_respFlowEnable = nullptr;
    QComboBox *m_respFlowDevice = nullptr;
    QComboBox *m_respFlowTerm = nullptr;
    QComboBox *m_respFlowSep = nullptr;
    QLineEdit *m_respFlowIdle = nullptr;
    QLineEdit *m_respFlowBusy = nullptr;
    QCheckBox *m_respCameraEnable = nullptr;
    QComboBox *m_respCameraDevice = nullptr;
    QComboBox *m_respCameraSep = nullptr;
    QLineEdit *m_respCameraOn = nullptr;
    QLineEdit *m_respCameraOff = nullptr;

    QPushButton *m_addDeviceBtn, *m_removeDeviceBtn, *m_configBtn, *m_readBtn;

    // Receive event tab
    QTableWidget *m_receiveEventTable;
    QPushButton *m_addReceiveEventBtn, *m_removeReceiveEventBtn, *m_editReceiveEventBtn;

    // Send event tab
    QTableWidget *m_sendEventTable;
    QPushButton *m_addSendEventBtn, *m_removeSendEventBtn, *m_editSendEventBtn;

    // Heartbeat tab
    QTableWidget *m_heartbeatTable;
    QPushButton *m_addHeartbeatBtn, *m_removeHeartbeatBtn;

    QPushButton *m_closeBtn;

    /// 设备表异步刷新挂起标志：把连续多个状态信号合并为一次重建
    bool m_deviceTableRefreshPending = false;
    /// clamp 过程中会 resize/move，避免 resizeEvent 重入
    bool m_clampingToScreen = false;
};
