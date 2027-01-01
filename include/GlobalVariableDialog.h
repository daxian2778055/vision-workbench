#ifndef GLOBALVARIABLEDIALOG_H
#define GLOBALVARIABLEDIALOG_H

#include <QDialog>
#include <QShowEvent>
#include <QTableWidget>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QComboBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QTextEdit>
#include <QDialogButtonBox>

class QLabel;

class GlobalVariableDialog : public QDialog
{
    Q_OBJECT

public:
    explicit GlobalVariableDialog(QWidget *parent = nullptr);
    ~GlobalVariableDialog();

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void addVariable();
    void removeVariable();
    void editVariable();
    void saveVariables();
    void loadVariables();
    void updateVariableTable();

private:
    QTableWidget *m_variableTable;
    QPushButton *m_addButton;
    QPushButton *m_removeButton;
    QPushButton *m_editButton;
    QPushButton *m_saveButton;
    QPushButton *m_loadButton;
    QDialogButtonBox *m_buttonBox;
    QLabel *m_readOnlyHint = nullptr;

    void setupUI();
    void setupConnections();
    void applyWritePermissions();
    bool ensureVariableWriteAllowed(const QString &action);
};

#endif // GLOBALVARIABLEDIALOG_H