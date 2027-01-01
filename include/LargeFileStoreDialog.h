#pragma once

#include <QDialog>

class QCheckBox;
class QShowEvent;
class QLineEdit;
class QSpinBox;
class QLabel;
class QTableWidget;
class QPushButton;

/// 采集策略（对标 VisionMaster 4.4 手册 11.5）：
/// 大文件存图开关 / 保存路径 / 每批张数 + 已生成 .dat 的解包。
class LargeFileStoreDialog : public QDialog
{
    Q_OBJECT
public:
    explicit LargeFileStoreDialog(QWidget *parent = nullptr);

    /// OP-083：与 LargeFileImageStore::settingsWriteRefusalReason 同口径。
    static QString writeRefusalReason();

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void applySettings();

private:
    void refreshWriteAccess();
    void loadSettingsToUi();
    void refreshBatchList();
    void refreshPendingLabel();
    void extractSelected();

    QCheckBox *m_enabledCheck = nullptr;
    QLineEdit *m_dirEdit = nullptr;
    QPushButton *m_browseBtn = nullptr;
    QSpinBox *m_batchSpin = nullptr;
    QPushButton *m_applyBtn = nullptr;
    QLabel *m_readOnlyHint = nullptr;
    QLabel *m_pendingLabel = nullptr;
    QTableWidget *m_table = nullptr;
    QPushButton *m_extractBtn = nullptr;
};
