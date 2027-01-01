#pragma once

#include <QDialog>
#include <QShowEvent>
#include <QTableWidget>
#include <QPushButton>
#include <QComboBox>
#include <QLineEdit>
#include <QCheckBox>
#include <QLabel>

/// 全局触发配置对话框 — 配置触发源到流程的映射表
class GlobalTriggerDialog : public QDialog
{
    Q_OBJECT
public:
    explicit GlobalTriggerDialog(QWidget *parent = nullptr);
    ~GlobalTriggerDialog() override;

    /// 全局触发配置写入的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString writeRefusalReason();

public slots:
    /// 外部导入/重载触发配置后刷新表（gtd 导入用）
    void refreshTriggerTable();

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void onAddStringTrigger();
    void onAddEventTrigger();
    void onRemoveTrigger();
    void onApply();

private:
    void setupUI();
    void refreshWriteAccess();

    QTableWidget *m_triggerTable;
    QPushButton *m_addStringBtn;
    QPushButton *m_addEventBtn;
    QPushButton *m_removeBtn;
    QPushButton *m_closeBtn;
    QLabel *m_infoLabel;
    QLabel *m_readOnlyHint;
};
