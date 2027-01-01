#ifndef GLOBALCAMERADIALOG_H
#define GLOBALCAMERADIALOG_H

#include <QDialog>
#include <QShowEvent>
#include <QTableWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QComboBox>
#include <QTextEdit>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QLabel>

class GlobalCameraDialog : public QDialog
{
    Q_OBJECT

public:
    explicit GlobalCameraDialog(QWidget *parent = nullptr);
    ~GlobalCameraDialog();

    /// 相机配置写入的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString writeRefusalReason();

 signals:
    void logMessage(const QString &message);

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void onCameraSelectionChanged(int index);
    void onBindDevice();
    void onUnbindDevice();
    void onRefreshDevices();
    void onReadParams();
    void onApplyParams();

private:
    void setupUI();
    void refreshWriteAccess();
    void loadCameras();
    void populatePixelFormatComboBox(void *hCamera = nullptr);
    void populateTriggerModeComboBox();
    void populateTriggerSourceComboBox();
    void loadParamsToUI(const QString &cameraName);
    void refreshDeviceList();
    void updateCameraStatus(const QString &cameraName);

    QComboBox *m_cameraListCombo;
    QComboBox *m_deviceComboBox;
    QPushButton *m_bindButton;
    QPushButton *m_unbindButton;
    QPushButton *m_refreshButton;
    QPushButton *m_readParamsButton;
    QPushButton *m_applyParamsButton;
    QLabel *m_cameraStatusLabel;
    QLabel *m_readOnlyHint;
    
    // 相机参数控件
    QDoubleSpinBox *m_exposureTimeSpinBox;
    QDoubleSpinBox *m_gainSpinBox;
    QDoubleSpinBox *m_frameRateSpinBox;
    QSpinBox *m_widthSpinBox;
    QSpinBox *m_heightSpinBox;
    QComboBox *m_pixelFormatComboBox;
    QComboBox *m_triggerModeComboBox;
    QComboBox *m_triggerSourceComboBox;
};

#endif // GLOBALCAMERADIALOG_H