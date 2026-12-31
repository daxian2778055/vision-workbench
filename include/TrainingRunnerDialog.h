#pragma once

#include "TrainingRunner.h"

#include <QDialog>
#include <QFutureWatcher>
#include <QCloseEvent>
#include <QShowEvent>

class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QLabel;

/// 训练编排对话框（2026-10-29）
///
/// 只把"环境已装好的训练机"变得好用：检测环境 → 拼命令 → 跑 → 看日志 → 取消。
/// 产线机没装环境时，这里会把"开始"禁用并说清缺什么，而不是让人点出一个莫名其妙的失败。
class TrainingRunnerDialog : public QDialog
{
    Q_OBJECT
public:
    explicit TrainingRunnerDialog(QWidget *parent = nullptr);

    /// OP-083：写闸优先、已登录非 Engineer 拒绝；空串放行（无会话单测夹具放行）。
    static QString writeRefusalReason();

protected:
    /// 训练中关窗不得静默杀进程（2026-10-28 复核 P3）：跑了几小时的训练
    /// 会被顺手关窗带走——与训练向导同一策略：请求取消 + 拒绝关闭。
    void closeEvent(QCloseEvent *e) override;
    void accept() override;
    void reject() override;
    void showEvent(QShowEvent *e) override;

private slots:
    void onProbeEnv();
    void onBrowsePython();
    void onBrowseYolox();
    void onBrowseExp();
    void onBrowseCkpt();
    void onStart();
    void onCancel();
    void refreshCommand();
    void onChooseOnnx();
    void onCopyExportCommand();
    void onApplyDetect();
    void onApplyCounting();

signals:
    /// 训练产物回填：请求主窗口插入算子并预填模型/类别路径（nodeType 为注册名）
    void applyModelRequested(const QString &nodeType, const QString &modelPath,
                             const QString &classesPath);

private:
    void refreshWriteAccess();
    QString buildProgram() const;
    QStringList buildArgs() const;
    QString buildExportCommand() const;
    QString discoverOnnx() const;
    QString resolveClasses(const QString &modelPath) const;
    void refreshArtifacts();
    void appendLog(const QString &line);
    void setRunning(bool on);
    void loadSettings();
    void saveSettings();
    void clampToHostOrScreen();

    QComboBox *m_trainer = nullptr;      /// 0=YOLOX 1=Ultralytics
    QLineEdit *m_python = nullptr;
    QLineEdit *m_yoloxDir = nullptr;
    QLineEdit *m_expOrWeights = nullptr;
    QLineEdit *m_dataYaml = nullptr;
    QLineEdit *m_ckpt = nullptr;
    QLineEdit *m_extra = nullptr;
    QSpinBox *m_epochs = nullptr;
    QSpinBox *m_imgsz = nullptr;
    QSpinBox *m_batch = nullptr;
    QComboBox *m_device = nullptr;
    QLabel *m_envLabel = nullptr;
    QPlainTextEdit *m_commandPreview = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QPushButton *m_startBtn = nullptr;
    QPushButton *m_cancelBtn = nullptr;
    QPushButton *m_probeBtn = nullptr;
    QPlainTextEdit *m_exportPreview = nullptr;   /// 导出 ONNX 命令（只读，可复制）
    QLabel *m_artifactLabel = nullptr;           /// 训练产物路径摘要
    QLabel *m_readOnlyHint = nullptr;            /// OP-083 只读态提示
    QPushButton *m_detectBtn = nullptr;          /// 插入 ONNX目标检测 并回填
    QPushButton *m_countBtn = nullptr;           /// 插入 流水线计数 并回填
    QString m_lastOnnx;                          /// 最近一次发现/手工选择的 ONNX
    QString m_lastClasses;                       /// 对应 classes.txt（可为空）
    TrainingRunner *m_runner = nullptr;
    /// 环境探测放到后台（2026-10-29 复核 P3-1）：probe 里 waitForFinished 默认 20 秒，
    /// 在界面线程同步等会让窗口像卡死。
    QFutureWatcher<TrainingRunner::EnvStatus> *m_probeWatcher = nullptr;
    bool m_envOk = false;
    /// 本轮训练开始时刻（毫秒）；产物发现只认不早于此时间的 best*.onnx，
    /// 否则 Ultralytics 每轮新建 trainN 目录时旧模型会被当成"本次产物"误报。
    qint64 m_runStartedMs = -1;
    /// 用户手工选过 ONNX 后，重新扫描只更新摘要、不覆盖手工路径。
    bool m_onnxManuallyChosen = false;
    /// 用户点了关闭/Esc：收尾后自动关窗（2026-10-29，与训练向导同策略）
    bool m_closeRequested = false;
};
