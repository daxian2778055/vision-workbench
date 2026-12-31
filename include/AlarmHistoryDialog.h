#pragma once

#include <QDialog>
#include <QTableWidget>
#include <QDateTimeEdit>
#include <QPushButton>
#include <QComboBox>

class AlarmHistoryDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AlarmHistoryDialog(QWidget *parent = nullptr);
    ~AlarmHistoryDialog();

    /// 清空报警历史的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString writeRefusalReason();

private slots:
    void onQuery();
    void onClear();

private:
    bool ensureWriteAllowed(const QString &action);
    void setupUI();
    void refreshAlarms();

    QTableWidget *m_alarmTable;
    QDateTimeEdit *m_fromDateTime;
    QDateTimeEdit *m_toDateTime;
    QPushButton *m_queryButton;
    QPushButton *m_clearButton;
    QPushButton *m_closeButton;
};
