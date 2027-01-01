#pragma once

#include <QDialog>
#include <QShowEvent>
#include <QComboBox>
#include <QLineEdit>
#include <QCheckBox>
#include <QSpinBox>
#include <QTableWidget>
#include <QPushButton>
#include <QJsonObject>

class ModbusNode; /// 前向声明，用于实时数据通信
class RegisterSpaceBar; /// VM 5.2.1 寄存器工具条（首地址/个数/同步/发送测试/最大化/空白行/清空）

/// Modbus 设备配置对话框 — 完整配置（角色切换、自动重连、轮询周期、寄存器表格、实时值、访问模式）
class ModbusConfigDialog : public QDialog
{
    Q_OBJECT
public:
    explicit ModbusConfigDialog(const QString &title,
                                ModbusNode *node = nullptr, ///< 关联的 Modbus 节点（用于实时数据）
                                QWidget *parent = nullptr,
                                bool readOnly = false);   ///< 监控模式：只看实时值，不许写/改配置
    bool isReadOnly() const { return m_readOnly; }

    void setConfig(const QJsonObject &config);
    QJsonObject config() const;

    /// 更新指定寄存器的显示值（由外部调用，例如来自 ModbusNode 的 registerCurrentValueChanged 信号）
    void updateRegisterValue(int address, double value, const QString &displayText);

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void onAddRegister();
    void onRemoveRegister();
    void onAccept();
    void onCellDoubleClicked(int row, int column);
    void onWriteValueToRegister(int row);
    void onRoleChanged(int index);

private:
    void setupUI();
    QJsonObject buildConfigFromForm() const;
    void loadConfigToForm(const QJsonObject &config);
    /// 空白地址行（工具条生成、仅地址列）就地补配置控件；已配置行不动
    void configureRow(int row);
    int registerAddressForRow(int row) const;
    void connectToNodeLiveUpdates();
    /// 切换角色后刷新控件可见性（服务器模式隐藏主机地址）
    void refreshRoleUi();
    /// 按连接类型（TCP/RTU）切换"主机地址/端口"与"串口参数"的可见性
    void refreshConnTypeUi();
    /// 刷新连接切换开关文字/样式
    void refreshToggleSwitch();

    /// setConfig 收到的原始配置：config() 从它起步再覆盖表单字段，
    /// 保住 dataUpload 等本对话框没有表单项的键（否则改一次寄存器就把上传闸打开）。
    QJsonObject m_originalConfig;

    QComboBox *m_roleCombo = nullptr;      ///< 客户端 / 服务器
    QComboBox *m_connType = nullptr;
    QLineEdit *m_host = nullptr;
    QLabel *m_hostLabel = nullptr;
    QSpinBox *m_port = nullptr;
    QLabel *m_portLabel = nullptr;
    // 从站监听地址（U-202 口径）：必填——留空即未配置，从站拒启动；显式 IP 字面量 = 只绑该网卡
    // （0.0.0.0 即显式全网卡）；无效值由节点侧拒启动（不静默回落）。
    QLineEdit *m_bindAddress = nullptr;
    QLabel *m_bindAddressLabel = nullptr;
    // RTU（RS485）串口参数：连接类型选 RTU 时显示（历史缺陷：有 RTU 选项但无任何串口字段）
    QComboBox *m_serialPortName = nullptr;
    QLabel *m_serialPortLabel = nullptr;
    QComboBox *m_serialBaudRate = nullptr;
    QLabel *m_serialBaudLabel = nullptr;
    // 数据位/停止位/校验：此前 UI 不产出、工厂不投递，节点虽读这几个键却永远吃默认 8/1/None，
    // 8E1/8O1（大量 Modbus RTU 设备的出厂设置）永远连不上且查不出原因。
    // 注意 stopBits 的取值直通 QSerialPort::StopBits 枚举（1=OneStop / 2=OneAndHalfStop / 3=TwoStop），
    // 与 SerialCommNode 的 1/2/3 自定义约定不同——QModbus 直接把该值当枚举用。
    QComboBox *m_serialDataBits = nullptr;
    QLabel *m_serialDataBitsLabel = nullptr;
    QComboBox *m_serialStopBits = nullptr;
    QLabel *m_serialStopBitsLabel = nullptr;
    QComboBox *m_serialParity = nullptr;
    QLabel *m_serialParityLabel = nullptr;
    QSpinBox *m_slaveAddress = nullptr;
    QCheckBox *m_autoReconnect = nullptr;
    /// S4「回写三段确认」的开关（默认关闭）：①发出写 → ②从站回执 OK → ③**回读同地址比对**，
    /// 不一致才经 communicationError 报警。此前只有节点参数、没有表单入口 → 配了看不见
    ///（与 autoReconnect 同病，本轮先补齐 Modbus/PLC 两个专用对话框）。
    QCheckBox *m_writeVerify = nullptr;
    QSpinBox *m_reconnectInterval = nullptr;
    QSpinBox *m_pollInterval = nullptr;
    QTableWidget *m_registerTable = nullptr;
    RegisterSpaceBar *m_spaceBar = nullptr;
    QPushButton *m_writeBtn = nullptr;
    QPushButton *m_toggleSwitch = nullptr; ///< 连接切换开关（服务器：开启服务器 / 客户端：连接服务器）

    ModbusNode *m_modbusNode = nullptr; ///< 用于实时显示和写入
    bool m_readOnly = false;  ///< 监控模式：隐藏连接/写入/增删/确定等改变设备状态的入口
};
