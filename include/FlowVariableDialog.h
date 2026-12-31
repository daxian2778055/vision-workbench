#pragma once

#include <QDialog>
#include <QMap>
#include "FlowScene.h"

class QTableWidget;
class QLineEdit;
class QComboBox;
class QPushButton;
class QLabel;

/// 当前流程的变量表 + Fixture 列表
class FlowVariableDialog : public QDialog
{
    Q_OBJECT
public:
    explicit FlowVariableDialog(FlowScene *scene, QWidget *parent = nullptr);

    /// 流程变量写操作拒绝原因（OP-083）：写闸优先，其次已登录非 Engineer；
    /// 空串 = 放行。
    static QString writeRefusalReason();

private slots:
    void addVariable();
    void removeVariable();
    void refreshTables();

private:
    bool ensureWriteAllowed(const QString &action);
    void refreshWriteAccess();

    FlowScene *m_scene = nullptr;
    QTableWidget *m_varTable = nullptr;
    QTableWidget *m_fixTable = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QComboBox *m_typeCombo = nullptr;
    QLineEdit *m_valueEdit = nullptr;
    QPushButton *m_addButton = nullptr;
    QPushButton *m_delButton = nullptr;
    QLabel *m_readOnlyHint = nullptr;
};
