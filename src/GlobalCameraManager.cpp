#include "GlobalCameraManager.h"
#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include "AppLog.h"
#include "SessionManager.h"
#include "MvCameraControl.h"
#include "PixelType.h"
#include "CameraAcquisitionRestart.h"
#include <QDateTime>
#include <QThread>

namespace {

/// MVS SDK 回调静态跳板：只把借来的帧缓冲转成与 SDK 头解耦的 GlobalCameraFrame，
/// 并立即分发给当前采集租约 owner；不碰 SDK 调用或 GUI。
void __stdcall globalSdkFrameCallback(unsigned char *pData,
                                      MV_FRAME_OUT_INFO_EX *pFrameInfo,
                                      void *pUser)
{
    auto *context = static_cast<GlobalCallbackContext *>(pUser);
    if (!context || !context->manager || !pData || !pFrameInfo)
        return;
    // 先把 manager/cameraName 拷成局部值：注销回调后 context 可能不再被回调线程持有，
    // 后续不得再解引用 context。
    GlobalCameraManager *manager = context->manager;
    const QString cameraName = context->cameraName;
    manager->enterGlobalCallback(cameraName);
    GlobalCameraFrame frame;
    frame.data = pData;
    frame.frameNum = pFrameInfo->nFrameNum;
    frame.hostTimestampMs = pFrameInfo->nHostTimeStamp > 0
        ? static_cast<qint64>(pFrameInfo->nHostTimeStamp)
        : QDateTime::currentMSecsSinceEpoch();
    frame.pixelType = pFrameInfo->enPixelType;
    frame.width = pFrameInfo->nWidth;
    frame.height = pFrameInfo->nHeight;
    frame.frameLen = pFrameInfo->nFrameLen;
    manager->dispatchGlobalFrame(cameraName, frame);
    manager->leaveGlobalCallback(cameraName);
}

}   // namespace

QMutex &GlobalCameraManager::sdkMutexFor(void *handle)
{
    // 按句柄分锁（r19 P1-4）：一把全局锁会把两台相机也串成一台；
    // 表本身由 s_mapMutex 保护，条目只增不减（句柄数量有界，锁对象极小）。
    static QMutex s_mapMutex;
    static QHash<void *, QMutex *> s_locks;
    QMutexLocker mapLocker(&s_mapMutex);
    QMutex *&slot = s_locks[handle];
    if (!slot)
        slot = new QMutex();
    return *slot;
}

GlobalCameraManager *GlobalCameraManager::instance()
{
    // C++11 起函数内静态变量的初始化由编译器保证线程安全（一次性初始化保护）。
    // 原实现是「非原子裸指针 + 双重检查锁」（DCLP）：第一次无锁读与写指针之间存在
    // 数据竞争，属未定义行为，可能返回未完全构造的对象。
    // 仍保持"常驻不析构"语义：句柄由 MainWindow::cleanupCameras 显式关闭，
    // 避免单例析构与 QApplication 析构顺序冲突。
    static GlobalCameraManager *s_instance = new GlobalCameraManager();
    return s_instance;
}

QString GlobalCameraManager::configWriteRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改相机配置（需要工程师或以上角色）");
    return QString();
}

GlobalCameraManager::GlobalCameraManager(QObject *parent)
    : QObject(parent)
{
    initializeDefaultCameras();
}

GlobalCameraManager::~GlobalCameraManager()
{
    for (auto it = m_cameraHandles.begin(); it != m_cameraHandles.end(); ++it) {
        void* hCamera = it.value();
        if (hCamera) {
            MV_CC_CloseDevice(hCamera);
            MV_CC_DestroyHandle(hCamera);
        }
    }
    m_cameraHandles.clear();
    QMutexLocker lck(&m_cameraConsumerMutex);
    m_cameraConsumers.clear();
}

void GlobalCameraManager::initializeDefaultCameras()
{
    for (int i = 1; i <= 8; i++) {
        QString cameraName = QString("Camera%1").arg(i);
        Camera camera;
        camera.name = cameraName;
        camera.deviceName = "";
        camera.description = "";
        camera.params = CameraParams();
        m_cameras[cameraName] = camera;
        m_cameraHandles[cameraName] = nullptr;
    }
}

// ──────────────────────────────────────────────────────
// Pixel Format helpers — 单一数据源，消除多处重复映射
// ──────────────────────────────────────────────────────

// 已知像素格式的枚举值 → 显示名称映射表
static const QHash<unsigned int, QString> &s_pixelFormatMap()
{
    static const QHash<unsigned int, QString> map = {
        {PixelType_Gvsp_Mono8,        QStringLiteral("Mono8")},
        {PixelType_Gvsp_Mono10,       QStringLiteral("Mono10")},
        {PixelType_Gvsp_Mono12,       QStringLiteral("Mono12")},
        {PixelType_Gvsp_BayerGR8,     QStringLiteral("BayerGR8")},
        {PixelType_Gvsp_BayerRG8,     QStringLiteral("BayerRG8")},
        {PixelType_Gvsp_BayerGB8,     QStringLiteral("BayerGB8")},
        {PixelType_Gvsp_BayerBG8,     QStringLiteral("BayerBG8")},
        {PixelType_Gvsp_RGB8_Packed,  QStringLiteral("RGB8")},
        {PixelType_Gvsp_BGR8_Packed,  QStringLiteral("BGR8")},
    };
    return map;
}

QList<QPair<QString, unsigned int>> GlobalCameraManager::getSupportedPixelFormats(void *hCamera)
{
    const auto &knownMap = s_pixelFormatMap();

    if (!hCamera) {
        QList<QPair<QString, unsigned int>> result;
        for (auto it = knownMap.cbegin(); it != knownMap.cend(); ++it) {
            result.append({it.value(), it.key()});
        }
        return result;
    }

    QList<QPair<QString, unsigned int>> formats;

    MVCC_ENUMVALUE stEnum;
    memset(&stEnum, 0, sizeof(MVCC_ENUMVALUE));
    int nRet = MV_CC_GetEnumValue(hCamera, "PixelFormat", &stEnum);
    if (nRet != MV_OK || stEnum.nSupportedNum == 0) {
        VFP_DEBUG << "无法获取相机支持的像素格式列表，使用默认列表";
        return {
            {QStringLiteral("Mono8"),  PixelType_Gvsp_Mono8},
            {QStringLiteral("RGB8"),   PixelType_Gvsp_RGB8_Packed},
            {QStringLiteral("BGR8"),   PixelType_Gvsp_BGR8_Packed},
        };
    }

    for (unsigned int i = 0; i < stEnum.nSupportedNum; ++i) {
        unsigned int nVal = stEnum.nSupportValue[i];
        QString displayName = knownMap.value(nVal);
        if (displayName.isEmpty()) {
            // 未知枚举值 → 从相机获取符号名
            MVCC_ENUMENTRY stEntry;
            memset(&stEntry, 0, sizeof(MVCC_ENUMENTRY));
            stEntry.nValue = nVal;
            if (MV_CC_GetEnumEntrySymbolic(hCamera, "PixelFormat", &stEntry) == MV_OK) {
                displayName = QString::fromUtf8(stEntry.chSymbolic);
            }
        }
        if (displayName.isEmpty()) continue;
        bool dup = false;
        for (const auto &pair : formats) {
            if (pair.first == displayName || pair.second == nVal) { dup = true; break; }
        }
        if (!dup) formats.append({displayName, nVal});
    }

    VFP_DEBUG << "相机支持" << formats.size() << "种像素格式";
    return formats;
}

QString GlobalCameraManager::pixelFormatEnumToName(unsigned int enumValue)
{
    const auto &map = s_pixelFormatMap();
    return map.value(enumValue);
}

unsigned int GlobalCameraManager::pixelFormatNameToEnum(const QString &name)
{
    const auto &map = s_pixelFormatMap();
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        if (it.value() == name)
            return it.key();
    }
    return 0;
}

unsigned int GlobalCameraManager::readPixelFormatValue(void *hCamera)
{
    if (!hCamera) return 0;
    // 由调用方持同一把句柄锁（readCameraParams / 参数应用 / 面板刷新），避免嵌套自锁
    MVCC_ENUMVALUE stVal;
    memset(&stVal, 0, sizeof(MVCC_ENUMVALUE));
    if (MV_CC_GetEnumValue(hCamera, "PixelFormat", &stVal) != MV_OK)
        return 0;
    return stVal.nCurValue;
}

bool GlobalCameraManager::writePixelFormatValue(void *hCamera, unsigned int enumValue)
{
    if (!hCamera || enumValue == 0) return false;
    // 调用方（相机管理面板「应用参数」）持同一把句柄锁，避免嵌套自锁
    return CameraAcquisitionRestart::apply(
        [hCamera] {
            const int stopRet = MV_CC_StopGrabbing(hCamera);
            if (stopRet != MV_OK) VFP_DEBUG << "修改像素格式前停止采集失败:" << stopRet;
            return stopRet == MV_OK;
        },
        [hCamera, enumValue] {
            const int setRet = MV_CC_SetEnumValue(hCamera, "PixelFormat", enumValue);
            if (setRet != MV_OK) VFP_DEBUG << "设置像素格式失败:" << setRet;
            return setRet == MV_OK;
        },
        [hCamera] {
            const int startRet = MV_CC_StartGrabbing(hCamera);
            if (startRet != MV_OK) VFP_DEBUG << "修改像素格式后恢复采集失败:" << startRet;
            return startRet == MV_OK;
        });
}

// ──────────────────────────────────────────────────────
// 现有接口
// ──────────────────────────────────────────────────────

bool GlobalCameraManager::setCameraParams(const QString &cameraName, const CameraParams &params,
                                         unsigned int pixelFormatValue)
{
    return applyCameraParams(cameraName, params, true, pixelFormatValue);
}

bool GlobalCameraManager::applyCameraParams(const QString &cameraName, const CameraParams &params,
                                           bool applyTrigger, unsigned int pixelFormatValue)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "相机参数写入被写操作闸或角色权限拒绝:" << cameraName;
        return false;
    }
    void* hCamera = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            return false;
        }
        hCamera = m_cameraHandles.value(cameraName, nullptr);
    }
    if (hCamera) {
        QMutexLocker sdkLock(&sdkMutexFor(hCamera));
        {
            QMutexLocker locker(&m_mutex);
            if (m_cameraHandles.value(cameraName, nullptr) != hCamera)
                return false; // 等待句柄锁期间相机可能已经关闭
        }
        int nRet = 0;
        bool allOk = true;
        nRet = MV_CC_SetFloatValue(hCamera, "ExposureTime", static_cast<float>(params.exposureTime));
        if (nRet != MV_OK) { allOk = false; VFP_DEBUG << "设置曝光时间到设备失败，错误码:" << nRet; }
        nRet = MV_CC_SetFloatValue(hCamera, "Gain", static_cast<float>(params.gain));
        if (nRet != MV_OK) { allOk = false; VFP_DEBUG << "设置增益到设备失败，错误码:" << nRet; }
        nRet = MV_CC_SetFloatValue(hCamera, "AcquisitionFrameRate", static_cast<float>(params.frameRate));
        if (nRet != MV_OK) { allOk = false; VFP_DEBUG << "设置帧率到设备失败:" << nRet; }

        // P5：触发模式/触发源原先 UI 收集了但根本没写硬件；readCameraParams 会读它们，
        // 用户改下拉点应用却毫无效果。按字符串的枚举语义下发（与 MVS 节点同口径）。
        if (applyTrigger) {
            const unsigned int modeVal = (params.triggerMode == QStringLiteral("On"))
                                             ? MV_TRIGGER_MODE_ON : MV_TRIGGER_MODE_OFF;
            nRet = MV_CC_SetEnumValue(hCamera, "TriggerMode", modeVal);
            if (nRet != MV_OK) { allOk = false; VFP_DEBUG << "设置触发模式失败:" << nRet; }
            if (params.triggerMode == QStringLiteral("On")) {
                unsigned int srcVal = MV_TRIGGER_SOURCE_LINE0;
                if (params.triggerSource == QStringLiteral("Software"))
                    srcVal = MV_TRIGGER_SOURCE_SOFTWARE;
                else if (params.triggerSource == QStringLiteral("Line1"))
                    srcVal = MV_TRIGGER_SOURCE_LINE1;
                else if (params.triggerSource == QStringLiteral("Line2"))
                    srcVal = MV_TRIGGER_SOURCE_LINE2;
                else if (params.triggerSource == QStringLiteral("Line3"))
                    srcVal = MV_TRIGGER_SOURCE_LINE3;
                nRet = MV_CC_SetEnumValue(hCamera, "TriggerSource", srcVal);
                if (nRet != MV_OK) { allOk = false; VFP_DEBUG << "设置触发源失败:" << nRet; }
            }
        }
        unsigned int format = pixelFormatValue != 0 ? pixelFormatValue : pixelFormatNameToEnum(params.pixelFormat);
        if (format == 0) {
            // 非内置格式由设备枚举解析，不能把 UI 支持的未知符号名静默忽略。
            for (const auto &entry : getSupportedPixelFormats(hCamera)) {
                if (entry.first == params.pixelFormat) { format = entry.second; break; }
            }
        }
        // 不因格式值相同而跳过采集恢复检查：上次 StartGrabbing 可能失败。
        if (format == 0 || !writePixelFormatValue(hCamera, format))
            allOk = false;
        // 只在整组应用成功后确认缓存；失败时不把期望值伪装为已生效值。
        if (allOk) {
            QMutexLocker locker(&m_mutex);
            if (m_cameraHandles.value(cameraName, nullptr) != hCamera)
                return false;
            auto &confirmed = m_cameras[cameraName].params;
            confirmed.exposureTime = params.exposureTime;
            confirmed.gain = params.gain;
            confirmed.frameRate = params.frameRate;
            confirmed.pixelFormat = params.pixelFormat;
            if (applyTrigger) {
                confirmed.triggerMode = params.triggerMode;
                if (params.triggerMode == QStringLiteral("On"))
                    confirmed.triggerSource = params.triggerSource;
            }
        }
        VFP_DEBUG << (allOk ? "相机参数应用成功:" : "相机参数未全部应用，请读取设备参数:") << cameraName;
        return allOk;
    }
    return false;   // P5：相机未打开 ≠ 参数应用成功
}

bool GlobalCameraManager::setCameraParams(const QString &cameraName, double exposureTime, double gain, double frameRate, const QString &pixelFormat)
{
    CameraParams params;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            return false;
        }
        params = m_cameras.value(cameraName).params;
    }
    params.exposureTime = exposureTime;
    params.gain = gain;
    params.frameRate = frameRate;
    params.pixelFormat = pixelFormat;
    return applyCameraParams(cameraName, params, false, 0);
}

// ──────────────────────────────────────────────────────
// 其余方法保持不变
// ──────────────────────────────────────────────────────

bool GlobalCameraManager::cameraExists(const QString &name) const
{
    QMutexLocker locker(&m_mutex);
    return m_cameras.contains(name);
}

QMap<QString, GlobalCameraManager::Camera> GlobalCameraManager::cameras() const
{
    QMutexLocker locker(&m_mutex);
    return m_cameras;
}

int GlobalCameraManager::cameraCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_cameras.size();
}

GlobalCameraManager::Camera GlobalCameraManager::getCamera(const QString &cameraName) const
{
    QMutexLocker locker(&m_mutex);
    if (m_cameras.contains(cameraName)) {
        return m_cameras[cameraName];
    }
    return Camera();
}

bool GlobalCameraManager::setCameraDevice(const QString &cameraName, const QString &deviceName)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "相机设备绑定被写操作闸或角色权限拒绝:" << cameraName << deviceName;
        return false;
    }
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            return false;
        }
        // P5：UI 上 "[已被占用]" 原先只是装饰——同一物理设备会被多个相机绑定/打开。
        // 真正拒绝重复绑定（允许同名重复设置，便于刷新时回写同一台）。
        if (!deviceName.isEmpty()) {
            for (auto it = m_cameras.constBegin(); it != m_cameras.constEnd(); ++it) {
                if (it.key() != cameraName && it.value().deviceName == deviceName)
                    return false;
            }
        }
        m_cameras[cameraName].deviceName = deviceName;
    }
    emit cameraChanged(cameraName, deviceName);
    return true;
}

bool GlobalCameraManager::removeCameraDevice(const QString &cameraName)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "相机设备解绑被写操作闸或角色权限拒绝:" << cameraName;
        return false;
    }
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            return false;
        }
    }
    // 解绑前必须关相机，且沿用同一条消费者闸（2026-10-25 复核 P2-4 残留）：
    // 原实现只在"已打开"时才 close 且忽略返回值，于是"未打开但有消费者"时照样清掉绑定，
    // 旁路了 closeCamera 的闸。closeCamera 未打开时返回 true、有消费者时返回 false。
    if (!closeCamera(cameraName)) {
        VFP_DEBUG << "拒绝解除设备绑定（相机仍被消费者占用）:" << cameraName
                  << consumersForCamera(cameraName);
        return false;
    }
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            return false;
        }
        m_cameras[cameraName].deviceName = "";
    }
    emit cameraChanged(cameraName, "");
    return true;
}

bool GlobalCameraManager::isDeviceUsedByOtherCamera(const QString &deviceName, const QString &excludeCameraName) const
{
    if (deviceName.isEmpty()) return false;
    QMutexLocker locker(&m_mutex);
    for (auto it = m_cameras.begin(); it != m_cameras.end(); ++it) {
        if (it.key() != excludeCameraName && it.value().deviceName == deviceName)
            return true;
    }
    return false;
}

bool GlobalCameraManager::isCameraOpen(const QString &cameraName) const
{
    QMutexLocker locker(&m_mutex);
    return m_cameraHandles.contains(cameraName) && m_cameraHandles[cameraName] != nullptr;
}

bool GlobalCameraManager::isCameraBound(const QString &cameraName) const
{
    QMutexLocker locker(&m_mutex);
    if (!m_cameras.contains(cameraName)) return false;
    return !m_cameras[cameraName].deviceName.isEmpty();
}

void GlobalCameraManager::updateCameraCache(const QString &cameraName, const CameraParams &params)
{
    QMutexLocker locker(&m_mutex);
    if (m_cameras.contains(cameraName)) {
        m_cameras[cameraName].params = params;
        VFP_DEBUG << "更新相机缓存:" << cameraName << "pixelFormat =" << params.pixelFormat;
    }
}

void GlobalCameraManager::updateCameraPixelFormatCache(const QString &cameraName,
                                                       const QString &pixelFormat)
{
    QMutexLocker locker(&m_mutex);
    auto it = m_cameras.find(cameraName);
    if (it != m_cameras.end()) {
        it->params.pixelFormat = pixelFormat;   // 其余字段原样保留（P5）
        VFP_DEBUG << "更新相机像素格式缓存:" << cameraName << pixelFormat;
    }
}

// ──────────────────────────────────────────────────────

// 帮助函数：从枚举值查找显示名称
// 优先用 fallback 表（显示名如 "RGB8"），仅在不匹配时才用相机的原生符号名
static QString enumValueToDisplayName(unsigned int val, void *hCamera)
{
    const auto &map = s_pixelFormatMap();
    QString name = map.value(val);
    if (!name.isEmpty()) return name;

    // 不在映射表中的值 → 尝试从相机获取符号名
    if (hCamera) {
        MVCC_ENUMENTRY stEntry;
        memset(&stEntry, 0, sizeof(MVCC_ENUMENTRY));
        stEntry.nValue = val;
        if (MV_CC_GetEnumEntrySymbolic(hCamera, "PixelFormat", &stEntry) == MV_OK) {
            return QString::fromUtf8(stEntry.chSymbolic);
        }
    }
    return QStringLiteral("Mono8");
}

bool GlobalCameraManager::readCameraParams(const QString &cameraName)
{
    void* hCamera = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            return false;
        }
        hCamera = m_cameraHandles.value(cameraName);
    }
    if (!hCamera) {
        VFP_DEBUG << "相机句柄无效:" << cameraName;
        return false;
    }
    QMutexLocker sdkLock(&sdkMutexFor(hCamera));   // 同一句柄的全部 SDK 读写串行（递归锁可嵌套）
    // AH8l：closeCamera 会先把表项置空再在 sdk 锁内拆句柄；复制出来后必须复核。
    if (!isHandleCurrent(cameraName, hCamera)) {
        VFP_DEBUG << "相机句柄已被拆除，放弃读取参数:" << cameraName;
        return false;
    }

    try {
        int nRet = 0;
        CameraParams params;
        
        // 读取曝光时间
        MVCC_FLOATVALUE stExposure;
        memset(&stExposure, 0, sizeof(MVCC_FLOATVALUE));
        nRet = MV_CC_GetFloatValue(hCamera, "ExposureTime", &stExposure);
        if (nRet == MV_OK) params.exposureTime = stExposure.fCurValue;
        else params.exposureTime = 10000.0;
        
        // 读取增益
        MVCC_FLOATVALUE stGain;
        memset(&stGain, 0, sizeof(MVCC_FLOATVALUE));
        nRet = MV_CC_GetFloatValue(hCamera, "Gain", &stGain);
        if (nRet == MV_OK) params.gain = stGain.fCurValue;
        else params.gain = 0.0;
        
        // 读取帧率
        MVCC_FLOATVALUE stFrameRate;
        memset(&stFrameRate, 0, sizeof(MVCC_FLOATVALUE));
        nRet = MV_CC_GetFloatValue(hCamera, "AcquisitionFrameRate", &stFrameRate);
        if (nRet == MV_OK) params.frameRate = stFrameRate.fCurValue;
        else params.frameRate = 30.0;
        
        // 读取图像宽度
        MVCC_INTVALUE stWidth;
        memset(&stWidth, 0, sizeof(MVCC_INTVALUE));
        nRet = MV_CC_GetIntValue(hCamera, "Width", &stWidth);
        if (nRet == MV_OK) params.width = stWidth.nCurValue;
        else params.width = 2448;
        
        // 读取图像高度
        MVCC_INTVALUE stHeight;
        memset(&stHeight, 0, sizeof(MVCC_INTVALUE));
        nRet = MV_CC_GetIntValue(hCamera, "Height", &stHeight);
        if (nRet == MV_OK) params.height = stHeight.nCurValue;
        else params.height = 2048;
        
        // 读取像素格式 — 整数枚举值 → 显示名称
        {
            unsigned int curVal = readPixelFormatValue(hCamera);
            params.pixelFormat = enumValueToDisplayName(curVal, hCamera);
            VFP_DEBUG << "读取像素格式: enum=" << curVal << "name=" << params.pixelFormat;
        }
        
        // 读取触发模式
        MVCC_ENUMVALUE stTriggerMode;
        memset(&stTriggerMode, 0, sizeof(MVCC_ENUMVALUE));
        nRet = MV_CC_GetEnumValue(hCamera, "TriggerMode", &stTriggerMode);
        params.triggerMode = (nRet == MV_OK && stTriggerMode.nCurValue == 0) ? "Off" : "On";
        
        // 读取触发源
        MVCC_ENUMVALUE stTriggerSource;
        memset(&stTriggerSource, 0, sizeof(MVCC_ENUMVALUE));
        nRet = MV_CC_GetEnumValue(hCamera, "TriggerSource", &stTriggerSource);
        if (nRet == MV_OK) {
            switch (stTriggerSource.nCurValue) {
            case 0: params.triggerSource = "Line0"; break;
            case 1: params.triggerSource = "Line1"; break;
            case 2: params.triggerSource = "Line2"; break;
            case 3: params.triggerSource = "Line3"; break;
            case 4: case 7: params.triggerSource = "Software"; break;
            default: params.triggerSource = "Line0"; break;
            }
        } else {
            params.triggerSource = "Line0";
        }
        
        {
            QMutexLocker locker(&m_mutex);
            if (m_cameras.contains(cameraName)) {
                m_cameras[cameraName].params = params;
            }
        }
        VFP_DEBUG << "相机参数读取成功:" << cameraName;
        return true;
    } catch (...) {
        VFP_DEBUG << "读取相机参数时发生异常";
        return false;
    }
}

void* GlobalCameraManager::getCameraHandle(const QString &cameraName)
{
    QMutexLocker locker(&m_mutex);
    if (m_cameraHandles.contains(cameraName)) {
        return m_cameraHandles[cameraName];
    }
    return nullptr;
}

bool GlobalCameraManager::isHandleCurrent(const QString &cameraName, void *handle) const
{
    if (cameraName.isEmpty() || !handle)
        return false;
    QMutexLocker locker(&m_mutex);
    return m_cameraHandles.value(cameraName, nullptr) == handle;
}

bool GlobalCameraManager::setCameraLineMode(const QString &cameraName, int lineIndex, int mode)
{
    void *hCamera = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        if (m_cameraHandles.contains(cameraName))
            hCamera = m_cameraHandles[cameraName];
    }
    if (!hCamera) {
        VFP_DEBUG << "setCameraLineMode 失败：相机未打开/未找到" << cameraName;
        return false;
    }
    // AH8l：IO 线操作也必须进同句柄 sdk 锁并复核句柄，否则解绑/关窗时 UAF。
    QMutexLocker sdkLock(&sdkMutexFor(hCamera));
    if (!isHandleCurrent(cameraName, hCamera)) {
        VFP_DEBUG << "相机句柄已被拆除，放弃设置线方向:" << cameraName;
        return false;
    }
    // 线方向：GenICam LineMode 枚举 Input=0 / Output=1
    int nRet = MV_CC_SetEnumValue(hCamera, "LineSelector", static_cast<unsigned int>(lineIndex));
    if (nRet != MV_OK) {
        VFP_DEBUG << "setCameraLineMode LineSelector 失败，错误码:" << nRet;
        return false;
    }
    nRet = MV_CC_SetEnumValue(hCamera, "LineMode", static_cast<unsigned int>(mode));
    if (nRet != MV_OK) {
        VFP_DEBUG << "setCameraLineMode LineMode 失败，错误码:" << nRet;
        return false;
    }
    return true;
}

bool GlobalCameraManager::setCameraLineValue(const QString &cameraName, int lineIndex, bool value)
{
    void *hCamera = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        if (m_cameraHandles.contains(cameraName))
            hCamera = m_cameraHandles[cameraName];
    }
    if (!hCamera) {
        VFP_DEBUG << "setCameraLineValue 失败：相机未打开/未找到" << cameraName;
        return false;
    }
    QMutexLocker sdkLock(&sdkMutexFor(hCamera));
    if (!isHandleCurrent(cameraName, hCamera)) {
        VFP_DEBUG << "相机句柄已被拆除，放弃写线状态:" << cameraName;
        return false;
    }
    int nRet = MV_CC_SetEnumValue(hCamera, "LineSelector", static_cast<unsigned int>(lineIndex));
    if (nRet != MV_OK) {
        VFP_DEBUG << "setCameraLineValue LineSelector 失败，错误码:" << nRet;
        return false;
    }
    // 写入前确保该线为输出方向，避免对输入线误写
    nRet = MV_CC_SetEnumValue(hCamera, "LineMode", 1);
    if (nRet != MV_OK) {
        VFP_DEBUG << "setCameraLineValue LineMode 失败，错误码:" << nRet;
        return false;
    }
    nRet = MV_CC_SetBoolValue(hCamera, "LineStatus", value ? true : false);
    if (nRet != MV_OK) {
        VFP_DEBUG << "setCameraLineValue LineStatus 失败，错误码:" << nRet;
        return false;
    }
    return true;
}

bool GlobalCameraManager::getCameraLineValue(const QString &cameraName, int lineIndex, bool &value)
{
    void *hCamera = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        if (m_cameraHandles.contains(cameraName))
            hCamera = m_cameraHandles[cameraName];
    }
    if (!hCamera) {
        VFP_DEBUG << "getCameraLineValue 失败：相机未打开/未找到" << cameraName;
        return false;
    }
    QMutexLocker sdkLock(&sdkMutexFor(hCamera));
    if (!isHandleCurrent(cameraName, hCamera)) {
        VFP_DEBUG << "相机句柄已被拆除，放弃读线状态:" << cameraName;
        return false;
    }
    int nRet = MV_CC_SetEnumValue(hCamera, "LineSelector", static_cast<unsigned int>(lineIndex));
    if (nRet != MV_OK) {
        VFP_DEBUG << "getCameraLineValue LineSelector 失败，错误码:" << nRet;
        return false;
    }
    bool b = false;
    nRet = MV_CC_GetBoolValue(hCamera, "LineStatus", &b);
    if (nRet != MV_OK) {
        VFP_DEBUG << "getCameraLineValue LineStatus 失败，错误码:" << nRet;
        return false;
    }
    value = b;
    return true;
}

bool GlobalCameraManager::openCamera(const QString &cameraName)
{
    QString deviceName;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            VFP_DEBUG << "相机不存在:" << cameraName;
            return false;
        }
        deviceName = m_cameras[cameraName].deviceName;
        if (deviceName.isEmpty()) {
            VFP_DEBUG << "相机未绑定设备:" << cameraName;
            return false;
        }
        if (m_cameraHandles.contains(cameraName) && m_cameraHandles[cameraName] != nullptr) {
            VFP_DEBUG << "相机已打开:" << cameraName;
            return true;
        }
    }
    
    VFP_DEBUG << "打开相机:" << cameraName;
    
    try {
        // 枚举设备
        MV_CC_DEVICE_INFO_LIST stDeviceList;
        memset(&stDeviceList, 0, sizeof(MV_CC_DEVICE_INFO_LIST));
        int nRet = MV_CC_EnumDevices(MV_GIGE_DEVICE | MV_USB_DEVICE, &stDeviceList);
        if (nRet != MV_OK) {
            VFP_DEBUG << "枚举设备失败，错误码:" << nRet;
            return false;
        }
        
        // 根据设备名称查找对应设备
        int deviceIndex = -1;
        int cameraNumber = -1;
        if (deviceName.startsWith("Camera ")) {
            cameraNumber = deviceName.mid(7).toInt() - 1;
        } else if (deviceName.startsWith("GigE: Camera ")) {
            int pos = deviceName.indexOf("Camera ") + 7;
            int endPos = deviceName.indexOf(" ", pos);
            cameraNumber = deviceName.mid(pos, endPos - pos).toInt() - 1;
        } else if (deviceName.startsWith("USB: Camera ")) {
            cameraNumber = deviceName.mid(11).toInt() - 1;
        }
        
        // 尝试通过完整名称匹配
        for (unsigned int i = 0; i < stDeviceList.nDeviceNum; i++) {
            MV_CC_DEVICE_INFO* pDeviceInfo = stDeviceList.pDeviceInfo[i];
            if (!pDeviceInfo) continue;
            
            if (pDeviceInfo->nTLayerType == MV_GIGE_DEVICE) {
                const auto& gigEInfo = pDeviceInfo->SpecialInfo.stGigEInfo;
                QString name = QString("GigE: Camera %1 (IP: %2.%3.%4.%5)")
                    .arg(i + 1)
                    .arg((gigEInfo.nCurrentIp >> 24) & 0xFF)
                    .arg((gigEInfo.nCurrentIp >> 16) & 0xFF)
                    .arg((gigEInfo.nCurrentIp >> 8) & 0xFF)
                    .arg(gigEInfo.nCurrentIp & 0xFF);
                if (name == deviceName) {
                    deviceIndex = static_cast<int>(i);
                    break;
                }
            } else if (pDeviceInfo->nTLayerType == MV_USB_DEVICE) {
                QString name = QString("USB: Camera %1").arg(i + 1);
                if (name == deviceName) {
                    deviceIndex = static_cast<int>(i);
                    break;
                }
            }
        }
        
        // 如果没找到，使用相机编号
        if (deviceIndex < 0 && cameraNumber >= 0 && static_cast<unsigned int>(cameraNumber) < stDeviceList.nDeviceNum) {
            deviceIndex = cameraNumber;
        }
        
        if (deviceIndex < 0) {
            VFP_DEBUG << "未找到匹配的设备:" << deviceName;
            return false;
        }
        
        MV_CC_DEVICE_INFO* pDeviceInfo = stDeviceList.pDeviceInfo[deviceIndex];
        
        // 创建句柄
        void* hCamera = nullptr;
        nRet = MV_CC_CreateHandle(&hCamera, pDeviceInfo);
        if (nRet != MV_OK || !hCamera) {
            VFP_DEBUG << "创建相机句柄失败，错误码:" << nRet;
            return false;
        }
        
        // 打开设备
        nRet = MV_CC_OpenDevice(hCamera);
        if (nRet != MV_OK) {
            VFP_DEBUG << "打开设备失败，错误码:" << nRet;
            MV_CC_DestroyHandle(hCamera);
            return false;
        }

        {
            QMutexLocker locker(&m_mutex);
            m_cameraHandles[cameraName] = hCamera;
        }
        
        // 开始采集（与取图/拆句柄同一把句柄锁）；若该相机已登记回调消费者，
        // 回调须在 StartGrabbing 前注册，否则重开后回调模式静默收不到帧。
        {
            QMutexLocker sdkLock(&sdkMutexFor(hCamera));
            if (hasGlobalFrameSink(cameraName)
                && !ensureGlobalSdkCallback(hCamera, cameraName, true, nullptr)) {
                nRet = -1;   // 回调注册失败按启动采集失败处理
            } else {
                nRet = MV_CC_StartGrabbing(hCamera);
            }
        }
        if (nRet != MV_OK) {
            // P5：采集没起来就不能报"已打开"——UI 显示已打开但取图必失败。
            // 与 MVS 节点 openCameraInThread 对同一情况的处理对齐：拆句柄、报失败。
            VFP_DEBUG << "开始采集失败，错误码:" << nRet;
            MV_CC_CloseDevice(hCamera);
            MV_CC_DestroyHandle(hCamera);
            {
                QMutexLocker locker(&m_mutex);
                m_cameraHandles.remove(cameraName);
            }
            emit cameraStatusChanged(cameraName, false);
            return false;
        }

        VFP_DEBUG << "相机打开成功:" << cameraName;
        emit cameraStatusChanged(cameraName, true);
        
        readCameraParams(cameraName);
        return true;
    } catch (const std::exception& e) {
        VFP_DEBUG << "打开相机时发生异常:" << e.what();
        return false;
    } catch (...) {
        VFP_DEBUG << "打开相机时发生未知异常";
        return false;
    }
}

bool GlobalCameraManager::closeCamera(const QString &cameraName, bool force)
{
    // 消费者闸（2026-10-25 复核 P2-4）：isCameraUsed 此前没有任何生产调用点——相机管理对话框
    // 是非模态的，运行中可以直接解绑；自动重连也会关掉一台可能被别的节点共享的全局相机。
    // 别的消费者正拿着裸句柄在 MV_CC_GetOneFrameTimeout 里，拆句柄就是 UAF。
    if (!force && isCameraUsed(cameraName)) {
        VFP_DEBUG << "拒绝关闭全局相机（仍有消费者）:" << cameraName
                  << consumersForCamera(cameraName);
        setLastCloseFailure(cameraName,
                            QStringLiteral("仍被 %1 个图像源使用（%2）")
                                .arg(consumersForCamera(cameraName).size())
                                .arg(consumersForCamera(cameraName).join(QStringLiteral(", "))));
        return false;
    }

    void* hCamera = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_cameras.contains(cameraName)) {
            locker.unlock();
            setLastCloseFailure(cameraName, QStringLiteral("相机不存在"));
            return false;
        }
        if (!m_cameraHandles.contains(cameraName) || m_cameraHandles[cameraName] == nullptr) {
            VFP_DEBUG << "相机未打开:" << cameraName;
            m_lastCloseFailures.remove(cameraName);
            return true;
        }
        hCamera = m_cameraHandles[cameraName];
        // 不在此处提前置空：若在飞回调 2000ms 未归零须保留表项与句柄，绝不能拆句柄。
    }
    
    VFP_DEBUG << "开始关闭相机:" << cameraName;
    try {
        // 与取图线程串行：句柄在锁内拆除，锁外的旧句柄缓存不会再被 SDK 使用。
        // 全局相机回调若仍注册，须先注销并等在飞回调归零，避免拆句柄时回调访问悬垂资源。
        QMutexLocker sdkLock(&sdkMutexFor(hCamera));
        ensureGlobalSdkCallback(hCamera, cameraName, false, nullptr);
        MV_CC_StopGrabbing(hCamera);
        for (int waited = 0;
             globalCallbacksInFlight(cameraName) > 0 && waited < 2000;
             waited += 10) {
            QThread::msleep(10);
        }
        if (globalCallbacksInFlight(cameraName) > 0) {
            // 半关闭比不关闭更危险：句柄留着但已停流，取图线程拿旧句柄只会空等。
            // 恢复采集；若在飞回调已归零且仍有消费者，立刻重绑 SDK 回调，避免节点继续等回调。
            VFP_DEBUG << "全局相机回调未在 2000 ms 内排空，跳过拆句柄并恢复同步拉帧（句柄留给进程退出时回收）:"
                      << cameraName;
            const int restartRet = MV_CC_StartGrabbing(hCamera);
            if (restartRet != MV_OK) {
                VFP_DEBUG << "全局相机恢复采集失败，错误码:" << restartRet << cameraName;
                emit cameraStatusChanged(cameraName, false);
            }
            // SDK 回调保持注销：在飞回调未归零时重绑会与回调线程竞态。
            // 下次 grabImage 会再次 registerGlobalFrameSink，按 Stop→Register→Start 重绑。
            setLastCloseFailure(cameraName,
                                QStringLiteral("回调未在 2000 ms 内排空，相机保持打开"));
            return false;
        }
        {
            QMutexLocker locker(&m_mutex);
            if (m_cameraHandles.value(cameraName) == hCamera)
                m_cameraHandles[cameraName] = nullptr;
            m_lastLeaseOwners.remove(cameraName);
            m_lastCloseFailures.remove(cameraName);
        }
        clearPendingUnownedFrames(cameraName);
        MV_CC_CloseDevice(hCamera);
        MV_CC_DestroyHandle(hCamera);
        VFP_DEBUG << "相机关闭成功:" << cameraName;
        emit cameraStatusChanged(cameraName, false);
        return true;
    } catch (const std::exception& e) {
        VFP_DEBUG << "关闭相机时发生异常:" << e.what();
        setLastCloseFailure(cameraName, QStringLiteral("关闭相机时发生异常: %1").arg(QString::fromUtf8(e.what())));
        return false;
    } catch (...) {
        VFP_DEBUG << "关闭相机时发生未知异常";
        setLastCloseFailure(cameraName, QStringLiteral("关闭相机时发生未知异常"));
        return false;
    }
}

QString GlobalCameraManager::lastCloseFailure(const QString &cameraName) const
{
    QMutexLocker locker(&m_mutex);
    return m_lastCloseFailures.value(cameraName);
}

void GlobalCameraManager::setLastCloseFailure(const QString &cameraName, const QString &reason)
{
    QMutexLocker locker(&m_mutex);
    m_lastCloseFailures.insert(cameraName, reason);
}

QStringList GlobalCameraManager::getAvailableDevices() const
{
    QStringList deviceNames;
    MV_CC_DEVICE_INFO_LIST stDeviceList;
    memset(&stDeviceList, 0, sizeof(MV_CC_DEVICE_INFO_LIST));
    int nRet = MV_CC_EnumDevices(MV_GIGE_DEVICE | MV_USB_DEVICE, &stDeviceList);
    if (nRet != MV_OK) {
        VFP_DEBUG << "枚举设备失败，错误码:" << nRet;
        return deviceNames;
    }
    
    VFP_DEBUG << "枚举到" << stDeviceList.nDeviceNum << "个设备";
    for (unsigned int i = 0; i < stDeviceList.nDeviceNum; i++) {
        MV_CC_DEVICE_INFO* pDeviceInfo = stDeviceList.pDeviceInfo[i];
        if (!pDeviceInfo) continue;
        
        QString deviceName;
        if (pDeviceInfo->nTLayerType == MV_GIGE_DEVICE) {
            const auto& gigEInfo = pDeviceInfo->SpecialInfo.stGigEInfo;
            QString ip = QString("%1.%2.%3.%4")
                .arg((gigEInfo.nCurrentIp >> 24) & 0xFF)
                .arg((gigEInfo.nCurrentIp >> 16) & 0xFF)
                .arg((gigEInfo.nCurrentIp >> 8) & 0xFF)
                .arg(gigEInfo.nCurrentIp & 0xFF);
            deviceName = QString("GigE: Camera %1 (IP: %2)").arg(i + 1).arg(ip);
        } else if (pDeviceInfo->nTLayerType == MV_USB_DEVICE) {
            deviceName = QString("USB: Camera %1").arg(i + 1);
        }
        if (!deviceName.isEmpty()) deviceNames.append(deviceName);
    }
    return deviceNames;
}

QJsonObject GlobalCameraManager::toJson() const
{
    QJsonObject root;
    QJsonArray camerasArray;
    {
        QMutexLocker locker(&m_mutex);
        for (auto it = m_cameras.begin(); it != m_cameras.end(); ++it) {
            QJsonObject cameraObj;
            cameraObj["name"] = it.key();
            cameraObj["deviceName"] = it.value().deviceName;
            cameraObj["description"] = it.value().description;

            const auto& params = it.value().params;
            QJsonObject paramsObj;
            paramsObj["exposureTime"] = params.exposureTime;
            paramsObj["gain"] = params.gain;
            paramsObj["frameRate"] = params.frameRate;
            paramsObj["width"] = params.width;
            paramsObj["height"] = params.height;
            paramsObj["pixelFormat"] = params.pixelFormat;
            paramsObj["triggerMode"] = params.triggerMode;
            paramsObj["triggerSource"] = params.triggerSource;
            cameraObj["params"] = paramsObj;
            camerasArray.append(cameraObj);
        }
    }
    root["cameras"] = camerasArray;
    return root;
}

void GlobalCameraManager::fromJson(const QJsonObject &json)
{
    QJsonArray camerasArray = json["cameras"].toArray();
    QStringList reboundOpen;   // 绑定设备变了且当前已打开的相机名
    QHash<QString, QString> reboundDevice;
    {
        QMutexLocker locker(&m_mutex);
        for (const QJsonValue &val : camerasArray) {
            QJsonObject cameraObj = val.toObject();
            QString name = cameraObj["name"].toString();
            if (!m_cameras.contains(name)) continue;
            const QString nextDevice = cameraObj["deviceName"].toString();
            // M 复核：从保存的方案/快照恢复时若同名相机改绑了别的物理设备，旧 SDK
            // 句柄仍是上一台设备；后续 openCamera 见句柄非空早退，节点会用旧句柄采图。
            if (m_cameras[name].deviceName != nextDevice
                && m_cameraHandles.value(name, nullptr)) {
                reboundOpen << name;
                reboundDevice.insert(name, nextDevice);
            }
            m_cameras[name].deviceName = nextDevice;
            m_cameras[name].description = cameraObj["description"].toString();

            QJsonObject paramsObj = cameraObj["params"].toObject();
            m_cameras[name].params.exposureTime = paramsObj["exposureTime"].toDouble();
            m_cameras[name].params.gain = paramsObj["gain"].toDouble();
            m_cameras[name].params.frameRate = paramsObj["frameRate"].toDouble();
            m_cameras[name].params.width = paramsObj["width"].toInt();
            m_cameras[name].params.height = paramsObj["height"].toInt();
            m_cameras[name].params.pixelFormat = paramsObj["pixelFormat"].toString();
            m_cameras[name].params.triggerMode = paramsObj["triggerMode"].toString();
            m_cameras[name].params.triggerSource = paramsObj["triggerSource"].toString();
        }
    }
    // 拆句柄必须发生在 m_mutex 之外（closeCamera 自己取锁）；持旧句柄的取图线程
    // 由同一把 sdkMutexFor 串行化，拆句柄不会与在飞 SDK 调用并发。
    for (const QString &name : reboundOpen) {
        closeCamera(name, true);
        emit cameraChanged(name, reboundDevice.value(name));
    }
}

bool GlobalCameraManager::saveToFile(const QString &fileName) const
{
    // OP-083：相机注册表落盘同样受写闸与角色闸约束。
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "相机注册表保存被写操作闸或角色权限拒绝:" << fileName;
        return false;
    }
    QJsonDocument doc(toJson());
    // OP-081：旧相机注册表若已损坏/不可解析，覆盖前先原样另存 .corrupt；备份失败拒绝覆盖。
    if (QFile::exists(fileName)) {
        QFile existing(fileName);
        const bool readable = existing.open(QIODevice::ReadOnly);
        const QJsonDocument old = readable ? QJsonDocument::fromJson(existing.readAll())
                                           : QJsonDocument();
        const bool validLibrary = old.isObject()
            && old.object().value(QStringLiteral("cameras")).isArray();
        if (!validLibrary) {
            const QString backupPath = fileName + QStringLiteral(".corrupt");
            if ((QFile::exists(backupPath) && !QFile::remove(backupPath))
                || !QFile::copy(fileName, backupPath)) {
                VFP_DEBUG << "Failed to back up corrupt camera registry before overwrite:" << fileName;
                return false;
            }
        }
    }
    // 原子写（QSaveFile）：相机注册表是全局单文件，写坏即相机全丢
    QSaveFile file(fileName);
    if (file.open(QIODevice::WriteOnly)) {
        const QByteArray payload = doc.toJson();
        if (file.write(payload) == payload.size() && file.commit())
            return true;
        file.cancelWriting();
    }
    return false;
}

bool GlobalCameraManager::loadFromFile(const QString &fileName)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) return false;

    QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();
    if (!doc.isObject()) return false;
    // OP-081/OP-083：拒载缺少 cameras 数组的对象文件，不能把空对象当“加载成功”。
    if (!doc.object().value(QStringLiteral("cameras")).isArray()) {
        VFP_DEBUG << "Wrong schema in camera registry file" << fileName;
        return false;
    }

    fromJson(doc.object());
    return true;
}

bool GlobalCameraManager::isCameraUsed(const QString &cameraName) const
{
    QMutexLocker lck(&m_cameraConsumerMutex);
    return m_cameraConsumers.contains(cameraName) && !m_cameraConsumers[cameraName].isEmpty();
}

bool GlobalCameraManager::closeIfSoleConsumer(const QString &cameraName,
                                              const QString &consumerInstanceId)
{
    // AH7f：把"确认唯一消费者"和"强拆句柄"放进同一临界区。
    // 原实现在 MVS 节点里先 consumersForCamera 取快照、判断完再 closeCamera(force)，
    // 中间另一个节点 markCameraUsed 就能拿到旧句柄后被拆掉 -> UAF。
    QMutexLocker lck(&m_cameraConsumerMutex);
    const auto it = m_cameraConsumers.constFind(cameraName);
    if (it == m_cameraConsumers.constEnd() || it.value().size() != 1
        || !it.value().contains(consumerInstanceId)) {
        return false;
    }
    return closeCamera(cameraName, /*force*/ true);
}

bool GlobalCameraManager::markCameraUsed(const QString &cameraName, const QString &consumerInstanceId)
{
    QMutexLocker lck(&m_cameraConsumerMutex);
    m_cameraConsumers[cameraName].insert(consumerInstanceId);
    return true;
}

void GlobalCameraManager::markCameraUnused(const QString &cameraName, const QString &consumerInstanceId)
{
    QMutexLocker lck(&m_cameraConsumerMutex);
    if (m_cameraConsumers.contains(cameraName)) {
        m_cameraConsumers[cameraName].remove(consumerInstanceId);
        if (m_cameraConsumers[cameraName].isEmpty()) {
            m_cameraConsumers.remove(cameraName);
        }
    }
}

QStringList GlobalCameraManager::consumersForCamera(const QString &cameraName) const
{
    QMutexLocker lck(&m_cameraConsumerMutex);
    if (m_cameraConsumers.contains(cameraName)) {
        return QStringList(m_cameraConsumers[cameraName].begin(), m_cameraConsumers[cameraName].end());
    }
    return {};
}

bool GlobalCameraManager::acquireCameraLease(const QString &cameraName, const QString &ownerId,
                                             int timeoutMs, QString *detail,
                                             const std::function<bool()> &cancelled)
{
    if (cameraName.isEmpty() || ownerId.isEmpty()) {
        if (detail)
            *detail = QStringLiteral("采集租约缺少相机名或持有者标识");
        return false;
    }
    QElapsedTimer timer;
    timer.start();
    QMutexLocker locker(&m_cameraLeaseMutex);
    for (;;) {
        const QString current = m_cameraLeases.value(cameraName);
        if (current.isEmpty() || current == ownerId) {
            m_cameraLeases.insert(cameraName, ownerId);
            m_lastLeaseOwners.insert(cameraName, ownerId);
            locker.unlock();
            flushPendingUnownedFrames(cameraName, ownerId);
            return true;
        }
        if (cancelled && cancelled()) {
            if (detail)
                *detail = QStringLiteral("相机 %1 采集租约等待已取消（当前持有者 %2）")
                              .arg(cameraName, current);
            return false;
        }
        const qint64 remaining = static_cast<qint64>(timeoutMs) - timer.elapsed();
        if (remaining <= 0) {
            if (detail)
                *detail = QStringLiteral("相机 %1 采集租约被 %2 占用，实际等待 %3 ms / 上限 %4 ms 超时")
                              .arg(cameraName, current)
                              .arg(timer.elapsed())
                              .arg(timeoutMs);
            return false;
        }
        m_cameraLeaseCond.wait(&m_cameraLeaseMutex,
                               static_cast<unsigned long>(qMin<qint64>(remaining, 50)));
    }
}

void GlobalCameraManager::releaseCameraLease(const QString &cameraName, const QString &ownerId)
{
    QMutexLocker locker(&m_cameraLeaseMutex);
    const auto it = m_cameraLeases.find(cameraName);
    if (it != m_cameraLeases.end() && it.value() == ownerId) {
        m_cameraLeases.erase(it);
        m_cameraLeaseCond.wakeAll();
    }
}

QString GlobalCameraManager::cameraLeaseOwner(const QString &cameraName) const
{
    QMutexLocker locker(&m_cameraLeaseMutex);
    return m_cameraLeases.value(cameraName);
}

void GlobalCameraManager::enterGlobalCallback(const QString &cameraName)
{
    // 计数必须在同一把锁内先于任何回调体工作可见：closeCamera/register/unregister 都按
    // 该计数等在飞回调归零，若先放行再补计数，关闭路径会读到 0 并提前拆句柄。
    QMutexLocker frameLock(&m_globalFrameMutex);
    m_globalCallbacksInFlightByCamera[cameraName] += 1;
}

void GlobalCameraManager::leaveGlobalCallback(const QString &cameraName)
{
    QMutexLocker frameLock(&m_globalFrameMutex);
    const int next = m_globalCallbacksInFlightByCamera.value(cameraName) - 1;
    if (next <= 0)
        m_globalCallbacksInFlightByCamera.remove(cameraName);
    else
        m_globalCallbacksInFlightByCamera[cameraName] = next;
}

int GlobalCameraManager::globalCallbacksInFlight(const QString &cameraName) const
{
    QMutexLocker frameLock(&m_globalFrameMutex);
    return m_globalCallbacksInFlightByCamera.value(cameraName);
}

bool GlobalCameraManager::ensureGlobalSdkCallback(void *hCamera, const QString &cameraName,
                                                  bool enable, QString *why)
{
    // 调用方须已持有 sdkMutexFor(hCamera)
    if (!hCamera || cameraName.isEmpty()) {
        if (why) *why = QStringLiteral("全局相机回调缺少句柄或相机名");
        return false;
    }
    if (enable) {
        std::shared_ptr<GlobalCallbackContext> context;
        {
            QMutexLocker frameLock(&m_globalFrameMutex);
            auto &slot = m_globalCallbackContexts[cameraName];
            if (!slot) {
                slot = std::make_shared<GlobalCallbackContext>();
                slot->manager = this;
                slot->cameraName = cameraName;
            }
            context = slot;
        }
        const int ret = MV_CC_RegisterImageCallBackEx(hCamera, &globalSdkFrameCallback, context.get());
        if (ret != MV_OK) {
            if (why) *why = QStringLiteral("注册全局相机 SDK 回调失败（错误码 %1）").arg(ret);
            return false;
        }
        QMutexLocker frameLock(&m_globalFrameMutex);
        m_globalSdkCallbackRegistered.insert(cameraName);
        return true;
    }
    const int ret = MV_CC_RegisterImageCallBackEx(hCamera, nullptr, nullptr);
    if (ret != MV_OK) {
        if (why) *why = QStringLiteral("注销全局相机 SDK 回调失败（错误码 %1）").arg(ret);
        return false;
    }
    // 只摘注册标记，不销毁 context：在飞回调可能仍持有 context 指针，
    // context 保留到管理器析构（按相机名有界）。
    QMutexLocker frameLock(&m_globalFrameMutex);
    m_globalSdkCallbackRegistered.remove(cameraName);
    return true;
}

bool GlobalCameraManager::hasGlobalFrameSink(const QString &cameraName) const
{
    QMutexLocker frameLock(&m_globalFrameMutex);
    return m_globalFrameBindings.contains(cameraName);
}

bool GlobalCameraManager::hasGlobalSdkCallback(const QString &cameraName) const
{
    QMutexLocker frameLock(&m_globalFrameMutex);
    return m_globalSdkCallbackRegistered.contains(cameraName);
}

quint64 GlobalCameraManager::takeUnownedFrameDrops(const QString &cameraName)
{
    QMutexLocker frameLock(&m_globalFrameMutex);
    const quint64 drops = m_unownedFrameDrops.value(cameraName);
    m_unownedFrameDrops.remove(cameraName);
    return drops;
}

bool GlobalCameraManager::registerGlobalFrameSink(const QString &cameraName,
                                                  const QString &ownerId,
                                                  IGlobalCameraFrameSink *sink,
                                                  QString *why)
{
    if (cameraName.isEmpty() || ownerId.isEmpty() || !sink) {
        if (why) *why = QStringLiteral("全局相机回调登记缺少相机名、消费者标识或回调入口");
        return false;
    }
    void *hCamera = getCameraHandle(cameraName);
    if (!hCamera) {
        if (why) *why = QStringLiteral("全局相机 %1 未打开，无法登记回调").arg(cameraName);
        return false;
    }
    QMutexLocker sdkLock(&sdkMutexFor(hCamera));
    if (!isHandleCurrent(cameraName, hCamera)) {
        if (why) *why = QStringLiteral("全局相机 %1 句柄已变更").arg(cameraName);
        return false;
    }
    bool needRegister = false;
    {
        QMutexLocker frameLock(&m_globalFrameMutex);
        // 同一相机允许多个消费者以 ownerId 分别登记；SDK 回调只注册一次。
        needRegister = !m_globalSdkCallbackRegistered.contains(cameraName);
    }
    if (needRegister) {
        // SDK 要求回调在 StartGrabbing 前注册；先停流、等在飞回调归零再注册并恢复采集。
        MV_CC_StopGrabbing(hCamera);
        for (int waited = 0;
             globalCallbacksInFlight(cameraName) > 0 && waited < 1000;
             waited += 5) {
            QThread::msleep(5);
        }
        if (globalCallbacksInFlight(cameraName) > 0) {
            MV_CC_StartGrabbing(hCamera);
            if (why) *why = QStringLiteral("全局相机 %1 在飞回调 1000 ms 内未归零").arg(cameraName);
            return false;
        }
        if (!ensureGlobalSdkCallback(hCamera, cameraName, true, why)) {
            MV_CC_StartGrabbing(hCamera);
            return false;
        }
        const int startRet = MV_CC_StartGrabbing(hCamera);
        if (startRet != MV_OK) {
            ensureGlobalSdkCallback(hCamera, cameraName, false, nullptr);
            if (why) *why = QStringLiteral("注册回调后恢复全局相机采集失败（错误码 %1）").arg(startRet);
            return false;
        }
    }
    {
        QMutexLocker frameLock(&m_globalFrameMutex);
        m_globalFrameBindings[cameraName].insert(ownerId, sink);
    }
    return true;
}

void GlobalCameraManager::unregisterGlobalFrameSink(const QString &cameraName,
                                                    const QString &ownerId)
{
    void *hCamera = nullptr;
    {
        QMutexLocker frameLock(&m_globalFrameMutex);
        auto it = m_globalFrameBindings.find(cameraName);
        if (it == m_globalFrameBindings.end() || !it.value().contains(ownerId))
            return;
        it.value().remove(ownerId);
        if (it.value().isEmpty())
            m_globalFrameBindings.erase(it);
        else
            return;   // 仍有其他消费者，保留 SDK 回调
        hCamera = getCameraHandle(cameraName);
    }
    if (!hCamera)
        return;
    QMutexLocker sdkLock(&sdkMutexFor(hCamera));
    if (!isHandleCurrent(cameraName, hCamera))
        return;
    MV_CC_StopGrabbing(hCamera);
    for (int waited = 0;
         globalCallbacksInFlight(cameraName) > 0 && waited < 1000;
         waited += 5) {
        QThread::msleep(5);
    }
    ensureGlobalSdkCallback(hCamera, cameraName, false, nullptr);
    MV_CC_StartGrabbing(hCamera);
    clearPendingUnownedFrames(cameraName);
}

void GlobalCameraManager::injectGlobalFrameBindingForTest(const QString &cameraName,
                                                          const QString &ownerId,
                                                          IGlobalCameraFrameSink *sink)
{
    QMutexLocker frameLock(&m_globalFrameMutex);
    if (sink) {
        m_globalFrameBindings[cameraName].insert(ownerId, sink);
    } else {
        auto it = m_globalFrameBindings.find(cameraName);
        if (it != m_globalFrameBindings.end()) {
            it->remove(ownerId);
            if (it->isEmpty())
                m_globalFrameBindings.erase(it);
        }
    }
    const bool noSinks = !m_globalFrameBindings.contains(cameraName);
    frameLock.unlock();
    if (noSinks) {
        QMutexLocker leaseLock(&m_cameraLeaseMutex);
        m_lastLeaseOwners.remove(cameraName);
        leaseLock.unlock();
        clearPendingUnownedFrames(cameraName);
    }
}

void GlobalCameraManager::clearPendingUnownedFrames(const QString &cameraName)
{
    QMutexLocker frameLock(&m_globalFrameMutex);
    m_pendingUnownedFrames.remove(cameraName);
}

void GlobalCameraManager::deliverOwnedGlobalFrame(const QString &cameraName,
                                                  const QString &ownerId,
                                                  const GlobalCameraFrame &frame)
{
    IGlobalCameraFrameSink *sink = nullptr;
    {
        QMutexLocker frameLock(&m_globalFrameMutex);
        sink = m_globalFrameBindings.value(cameraName).value(ownerId);
    }
    if (sink)
        sink->onGlobalFrame(cameraName, frame);
}

void GlobalCameraManager::flushPendingUnownedFrames(const QString &cameraName,
                                                   const QString &ownerId)
{
    QVector<PendingGlobalFrame> pending;
    IGlobalCameraFrameSink *sink = nullptr;
    {
        QMutexLocker frameLock(&m_globalFrameMutex);
        pending = m_pendingUnownedFrames.take(cameraName);
        sink = m_globalFrameBindings.value(cameraName).value(ownerId);
    }
    if (!sink || pending.isEmpty()) {
        if (!pending.isEmpty()) {
            QMutexLocker frameLock(&m_globalFrameMutex);
            m_unownedFrameDrops[cameraName] += static_cast<quint64>(pending.size());
        }
        return;
    }
    for (const PendingGlobalFrame &owned : pending) {
        GlobalCameraFrame frame;
        frame.data = owned.data.isEmpty()
            ? nullptr
            : reinterpret_cast<const unsigned char *>(owned.data.constData());
        frame.frameNum = owned.frameNum;
        frame.hostTimestampMs = owned.hostTimestampMs;
        frame.pixelType = owned.pixelType;
        frame.width = owned.width;
        frame.height = owned.height;
        frame.frameLen = owned.frameLen;
        sink->onGlobalFrame(cameraName, frame);
    }
}

void GlobalCameraManager::dispatchGlobalFrame(const QString &cameraName,
                                              const GlobalCameraFrame &frame)
{
    QHash<QString, IGlobalCameraFrameSink *> sinks;
    {
        QMutexLocker frameLock(&m_globalFrameMutex);
        sinks = m_globalFrameBindings.value(cameraName);
    }
    if (sinks.isEmpty())
        return;

    auto resolveOwner = [&](const QHash<QString, IGlobalCameraFrameSink *> &currentSinks) {
        QString targetOwner = cameraLeaseOwner(cameraName);
        if (targetOwner.isEmpty() || !currentSinks.contains(targetOwner)) {
            // 无采集租约（算法执行期间/等待下一轮）：投给最近持有租约者，绝不广播。
            QMutexLocker leaseLock(&m_cameraLeaseMutex);
            targetOwner = m_lastLeaseOwners.value(cameraName);
        }
        if (!targetOwner.isEmpty() && !currentSinks.contains(targetOwner))
            targetOwner.clear();
        if (targetOwner.isEmpty() && currentSinks.size() == 1)
            targetOwner = currentSinks.constBegin().key();
        return targetOwner;
    };

    QString targetOwner = resolveOwner(sinks);
    if (!targetOwner.isEmpty()) {
        flushPendingUnownedFrames(cameraName, targetOwner);
        deliverOwnedGlobalFrame(cameraName, targetOwner, frame);
        return;
    }

    // 多消费者且从未有过归属：SDK 缓冲只在回调期间有效，必须立刻拷贝暂存，
    // 待首次租约再投给持有者；绝不广播，也不静默丢弃。
    {
        QMutexLocker frameLock(&m_globalFrameMutex);
        auto &queue = m_pendingUnownedFrames[cameraName];
        constexpr int kMaxPendingUnownedFrames = 8;
        if (queue.size() >= kMaxPendingUnownedFrames) {
            m_unownedFrameDrops[cameraName] += 1;
            VFP_DEBUG << "全局相机无归属暂存已满，计入丢帧:" << cameraName;
        } else {
            PendingGlobalFrame owned;
            if (frame.data && frame.frameLen > 0)
                owned.data = QByteArray(reinterpret_cast<const char *>(frame.data),
                                        static_cast<int>(frame.frameLen));
            owned.frameNum = frame.frameNum;
            owned.hostTimestampMs = frame.hostTimestampMs;
            owned.pixelType = frame.pixelType;
            owned.width = frame.width;
            owned.height = frame.height;
            owned.frameLen = frame.frameLen;
            queue.append(owned);
        }
    }

    // 暂存期间若已有消费者拿到租约，立刻冲刷，避免帧停在队列里等下一帧。
    targetOwner = cameraLeaseOwner(cameraName);
    if (!targetOwner.isEmpty())
        flushPendingUnownedFrames(cameraName, targetOwner);
}
