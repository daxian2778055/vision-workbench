#ifndef GLOBALCAMERAMANAGER_H
#define GLOBALCAMERAMANAGER_H

#include <QObject>
#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QVector>
#include <QWaitCondition>

#include <atomic>
#include <functional>
#include <memory>

/// OP-040：MVS 回调帧的纯数据视图（与 MVS SDK 头解耦，供全局相机回调分发）。
struct GlobalCameraFrame {
    const unsigned char *data = nullptr;   ///< SDK 借来的缓冲，消费者须立即拷贝
    quint64 frameNum = 0;
    qint64 hostTimestampMs = 0;
    unsigned int pixelType = 0;
    unsigned int width = 0;
    unsigned int height = 0;
    unsigned int frameLen = 0;
};

class GlobalCameraManager;

/// MVS 回调静态跳板的上下文（pUser），地址稳定；仅供 GlobalCameraManager 内部与跳板使用。
struct GlobalCallbackContext {
    GlobalCameraManager *manager = nullptr;
    QString cameraName;
};

/// 全局相机回调帧消费者：由 GlobalCameraManager 按采集租约 owner 分发。
class IGlobalCameraFrameSink
{
public:
    virtual ~IGlobalCameraFrameSink() = default;
    virtual void onGlobalFrame(const QString &cameraName, const GlobalCameraFrame &frame) = 0;
};

// 相机参数结构体
struct CameraParams {
    double exposureTime;       // 曝光时间 (微秒)
    double gain;               // 增益 (dB)
    double frameRate;          // 帧率 (fps)
    int width;                 // 图像宽度
    int height;                // 图像高度
    QString pixelFormat;       // 像素格式
    QString triggerMode;       // 触发模式
    QString triggerSource;     // 触发源
    
    CameraParams()
        : exposureTime(10000.0)
        , gain(0.0)
        , frameRate(30.0)
        , width(2448)
        , height(2048)
        , pixelFormat("Mono8")
        , triggerMode("Off")
        , triggerSource("Line0")
    {}
};

class GlobalCameraManager : public QObject
{
    Q_OBJECT

public:

    /// 按句柄的 SDK 互斥（2026-10-30 r19 P1-4）：MVS SDK 对同一 handle 并发调用
/// 是 UB——两个节点共用一个全局相机时，取图/软触发/启停采集必须串行。
/// 返回的是**同一句柄同一把锁**（句柄销毁后可复用，锁本身只是一把互斥）。
    static QMutex &sdkMutexFor(void *handle);
    struct Camera {
        QString name;           // 全局相机名称
        QString deviceName;     // 绑定的设备名称
        QString description;    // 相机描述
        CameraParams params;    // 相机参数
    };

    static GlobalCameraManager *instance();

    /// 相机配置写操作拒绝原因（OP-083）：写闸优先，其次已登录非 Engineer；
    /// 空串 = 放行。仅用于界面/保存入口，fromJson 等载入路径不受此闸限制。
    static QString configWriteRefusalReason();

    // 获取所有全局相机
    QMap<QString, Camera> cameras() const;
    
    // 获取全局相机数量
    int cameraCount() const;

    // 设置相机设备
    bool setCameraDevice(const QString &cameraName, const QString &deviceName);

    // 移除相机设备绑定
    bool removeCameraDevice(const QString &cameraName);

    // 设置相机参数
    bool setCameraParams(const QString &cameraName, const CameraParams &params,
                         unsigned int pixelFormatValue = 0);
    
    // 设置相机参数（重载方法）
    bool setCameraParams(const QString &cameraName, double exposureTime, double gain, double frameRate, const QString &pixelFormat);

    // 检查相机是否存在
    bool cameraExists(const QString &name) const;

    // 检查设备是否已被其他相机绑定
    bool isDeviceUsedByOtherCamera(const QString &deviceName, const QString &excludeCameraName = "") const;

    // 保存全局相机到文件
    bool saveToFile(const QString &fileName) const;

    // 从文件加载全局相机
    bool loadFromFile(const QString &fileName);

    // 序列化到 JSON（供项目文件整体保存）
    QJsonObject toJson() const;
    // 从 JSON 恢复（供项目文件整体加载）
    void fromJson(const QJsonObject &json);

    // 获取可用的相机设备列表
    QStringList getAvailableDevices() const;

    // 打开相机
    bool openCamera(const QString &cameraName);

    // 关闭相机。
    // force=false（默认）：仍有消费者（isCameraUsed）时**拒绝关闭**并返回 false——否则就是
    //   在别人的 MV_CC_GetOneFrameTimeout 里拆句柄（2026-10-25 复核 P2-4）。
    // force=true：调用方明确知道自己在拆全场的相机（关机清理 / 自己是唯一消费者）。
    bool closeCamera(const QString &cameraName, bool force = false);
    /// 最近一次 closeCamera 失败原因（成功关闭后清空）。对话框据此区分“仍被占用”与“回调排空超时”。
    QString lastCloseFailure(const QString &cameraName) const;

    // 读取相机参数
    bool readCameraParams(const QString &cameraName);

    // 获取相机句柄
    void* getCameraHandle(const QString &cameraName);

    /// AH7e：缓存句柄是否仍是该全局相机的当前句柄。closeCamera 会先把
    /// m_cameraHandles[name] 置空再在 sdkMutex 内拆句柄；取图线程在每次 SDK 调用前
    /// 复核这一位，就不会在 cameraChanged 队列事件送达前继续用已被销毁的旧句柄。
    bool isHandleCurrent(const QString &cameraName, void *handle) const;

    /// AH7f：仅当 consumerId 是该相机唯一消费者时原子强拆（检查与拆句柄同一临界区），
    /// 避免 TOCTOU 让后来登记的节点握着旧句柄被拆。
    bool closeIfSoleConsumer(const QString &cameraName, const QString &consumerInstanceId);

    /// OP-040 共享相机单 owner 采集租约：同一全局相机同一时刻只允许一个流程持有
    /// "触发→取帧"整段采集权（sdkMutexFor 只串行单次 SDK 调用，挡不住另一流程在
    /// ClearImageBuffer 与 GetOneFrameTimeout 之间清掉刚触发的帧）。ownerId 为消费者实例 ID，
    /// 同一 owner 重入直接成功；等待超过 timeoutMs 返回 false 并在 detail 给出当前持有者
    /// 与等待时长（可见失败，不静默继续）。cancelled 非空时每 50ms 复核一次，返回 true 即放弃。
    bool acquireCameraLease(const QString &cameraName, const QString &ownerId, int timeoutMs,
                            QString *detail = nullptr,
                            const std::function<bool()> &cancelled = {});
    /// 释放采集租约（仅持有者本人释放有效；非持有者调用不改变租约）。
    void releaseCameraLease(const QString &cameraName, const QString &ownerId);
    /// 当前租约持有者（空 = 无人持有）。
    QString cameraLeaseOwner(const QString &cameraName) const;

    /// OP-040：为全局相机登记回调帧消费者。同一相机允许多个消费者（各自 ownerId），
    /// 只向 MVS SDK 注册一次回调；有采集租约时只投给持有者，无租约投给最近租约持有者
    /// （单消费者时投给它）。多消费者且从未有过归属时先拷贝暂存，待首次租约再投给持有者；
    /// 暂存溢出计入丢帧。同一 owner 重复登记会在 SDK 回调已被注销时重新绑定。
    /// 首次注册/末个注销在句柄锁内完成 StopGrabbing → 等在飞回调归零 → Register → StartGrabbing。
    bool registerGlobalFrameSink(const QString &cameraName, const QString &ownerId,
                                 IGlobalCameraFrameSink *sink, QString *why = nullptr);
    void unregisterGlobalFrameSink(const QString &cameraName, const QString &ownerId);
    bool hasGlobalFrameSink(const QString &cameraName) const;
    /// 该全局相机当前是否已向 SDK 注册图像回调（关闭超时后可能已注销）。
    bool hasGlobalSdkCallback(const QString &cameraName) const;
    /// 回调帧分发入口（SDK 回调线程与离线单测共用）：有租约投给持有者；
    /// 无租约投给最近租约持有者（单消费者时投给它），绝不广播给多个消费者。
    void dispatchGlobalFrame(const QString &cameraName, const GlobalCameraFrame &frame);
    /// 取走并清零该相机无归属暂存溢出计数（供图像源计入本轮丢帧）。
    quint64 takeUnownedFrameDrops(const QString &cameraName);
    /// 仅供离线单测注入绑定与最近租约持有者（不操作 SDK 句柄）；生产路径用 registerGlobalFrameSink。
    void injectGlobalFrameBindingForTest(const QString &cameraName, const QString &ownerId,
                                         IGlobalCameraFrameSink *sink);
    /// SDK 回调跳板用在飞计数进出（供匿名命名空间跳板访问，避免暴露 MVS 头到本头文件）。
    void enterGlobalCallback(const QString &cameraName);
    void leaveGlobalCallback(const QString &cameraName);

    /// 相机数字 IO：设置某条 IO 线的方向（mode: 0=输入, 1=输出）。需相机已打开。
    /// 走 MVS GenICam 特性 LineSelector / LineMode，返回是否成功。
    bool setCameraLineMode(const QString &cameraName, int lineIndex, int mode);

    /// 相机数字 IO：写入输出线状态（value=true/false）。内部确保该线为输出方向，
    /// 走 LineSelector / LineMode(Output) / LineStatus。返回是否成功。
    bool setCameraLineValue(const QString &cameraName, int lineIndex, bool value);

    /// 相机数字 IO：读取某条 IO 线状态（输入或输出回读），走 LineSelector / LineStatus。
    /// 成功时 *value 被填充，返回是否成功（失败时不修改 *value）。
    bool getCameraLineValue(const QString &cameraName, int lineIndex, bool &value);

    // 获取相机信息
    Camera getCamera(const QString &cameraName) const;

    // 检查相机是否打开
    bool isCameraOpen(const QString &cameraName) const;

    // 检查相机是否绑定了设备
    bool isCameraBound(const QString &cameraName) const;

    /// 仅更新内存缓存（不写入硬件），避免重复 StopGrabbing/StartGrabbing
    void updateCameraCache(const QString &cameraName, const CameraParams &params);

    /// 只更新像素格式一个字段（P5：MVS 节点应用像素格式时，不能用一份只填了
    /// pixelFormat 的默认 CameraParams 整体覆盖缓存，否则曝光/增益/帧率被重置成默认值）
    void updateCameraPixelFormatCache(const QString &cameraName, const QString &pixelFormat);

    /// 写入像素格式到硬件（使用整数枚举值，最可靠）
    /// 已在内部处理 StopGrabbing/StartGrabbing
    static bool writePixelFormatValue(void *hCamera, unsigned int enumValue);

    /// 读取当前像素格式的整数枚举值
    static unsigned int readPixelFormatValue(void *hCamera);

    /// 获取相机支持的像素格式列表（名称 + 枚举值）
    static QList<QPair<QString, unsigned int>> getSupportedPixelFormats(void *hCamera = nullptr);

    /// 将像素格式整数枚举值转换为显示名称（如 0x02180014 → "RGB8"）
    static QString pixelFormatEnumToName(unsigned int enumValue);

    /// 将像素格式显示名称转换为整数枚举值（如 "RGB8" → 0x02180014）
    static unsigned int pixelFormatNameToEnum(const QString &name);

signals:
    // 当全局相机发生变化时发出
    void cameraChanged(const QString &name, const QString &deviceName);

    // 当相机状态发生变化时发出
    void cameraStatusChanged(const QString &name, bool isOpen);

public:
    /// 是否存在至少一个算子占用该全局相机（任何 consumer）
    bool isCameraUsed(const QString &cameraName) const;

    /// 多台 MVS 图像源可共用同一全局相机名：每台算子传入稳定唯一的 consumerInstanceId
    bool markCameraUsed(const QString &cameraName, const QString &consumerInstanceId);

    /// 移除该算子对该全局相机名的登记（同名其它算子不受影响）
    void markCameraUnused(const QString &cameraName, const QString &consumerInstanceId);

    QStringList consumersForCamera(const QString &cameraName) const;

private:
    GlobalCameraManager(QObject *parent = nullptr);
    ~GlobalCameraManager();

    QMap<QString, Camera> m_cameras;
    QMap<QString, void *> m_cameraHandles;
    /// 全局相机名 -> 使用该名的算子实例 ID（可多个）
    QHash<QString, QSet<QString>> m_cameraConsumers;
    mutable QMutex m_cameraConsumerMutex;

    /// 保护 m_cameras / m_cameraHandles 的互斥锁（跨线程安全）
    mutable QMutex m_mutex;

    /// 全局相机名 -> 采集租约持有者（消费者实例 ID）；m_cameraLeaseMutex 保护
    QHash<QString, QString> m_cameraLeases;
    /// 相机名 → 最近持有采集租约的 ownerId（无租约期间回调帧归属依据）；m_cameraLeaseMutex 保护
    QHash<QString, QString> m_lastLeaseOwners;
    mutable QMutex m_cameraLeaseMutex;
    QWaitCondition m_cameraLeaseCond;

    /// 全局相机回调分发状态：cameraName → (ownerId → sink)，m_globalFrameMutex 保护
    QHash<QString, QHash<QString, IGlobalCameraFrameSink *>> m_globalFrameBindings;
    QHash<QString, std::shared_ptr<GlobalCallbackContext>> m_globalCallbackContexts;
    /// 多消费者且尚无租约归属时，先拷贝暂存回调帧，待首次 acquireCameraLease 再投递。
    struct PendingGlobalFrame {
        QByteArray data;
        quint64 frameNum = 0;
        qint64 hostTimestampMs = 0;
        unsigned int pixelType = 0;
        unsigned int width = 0;
        unsigned int height = 0;
        unsigned int frameLen = 0;
    };
    QHash<QString, QVector<PendingGlobalFrame>> m_pendingUnownedFrames;
    QHash<QString, quint64> m_unownedFrameDrops;
    QHash<QString, int> m_globalCallbacksInFlightByCamera;
    /// 已向 SDK 注册图像回调的相机。context 保留到管理器析构，
    /// 避免注销回调时在飞回调仍持有已释放的 context 指针。
    QSet<QString> m_globalSdkCallbackRegistered;
    mutable QMutex m_globalFrameMutex;
    QHash<QString, QString> m_lastCloseFailures;
    /// 在已持有 sdkMutexFor(hCamera) 时启停 SDK 图像回调（enable=true 注册，false 注销）。
    bool ensureGlobalSdkCallback(void *hCamera, const QString &cameraName,
                                 bool enable, QString *why);
    int globalCallbacksInFlight(const QString &cameraName) const;
    void setLastCloseFailure(const QString &cameraName, const QString &reason);
    void deliverOwnedGlobalFrame(const QString &cameraName, const QString &ownerId,
                                 const GlobalCameraFrame &frame);
    void flushPendingUnownedFrames(const QString &cameraName, const QString &ownerId);
    void clearPendingUnownedFrames(const QString &cameraName);

    void initializeDefaultCameras();
    bool applyCameraParams(const QString &cameraName, const CameraParams &params,
                           bool applyTrigger, unsigned int pixelFormatValue);
};

#endif // GLOBALCAMERAMANAGER_H
