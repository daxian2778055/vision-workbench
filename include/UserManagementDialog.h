#pragma once

#include <QDialog>
#include <QTableWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QComboBox>

class QLabel;

class UserManagementDialog : public QDialog
{
    Q_OBJECT

public:
    explicit UserManagementDialog(QWidget *parent = nullptr);
    ~UserManagementDialog();

    /// OP-083：写闸优先、其次已登录非 Admin 拒绝；空串放行。
    static QString writeRefusalReason();

protected:
    void showEvent(QShowEvent *event) override;

private slots:
    void onAddUser();
    void onRemoveUser();
    void refreshUserTable();

private:
    void setupUI();
    /// OP-083：只读提示 + 写按钮禁用，随登录角色/写闸实时刷新
    void refreshWriteAccess();

    QTableWidget *m_userTable;
    QPushButton *m_addButton;
    QPushButton *m_removeButton;
    QPushButton *m_closeButton;
    QLabel *m_readOnlyHint = nullptr;
};
