#ifndef MVSIMAGESOURCENODE_H
#define MVSIMAGESOURCENODE_H

// 工业相机取图：使用真实海康 MVS SDK（MvCameraControl.h + CameraParams.h）
#include <functional>
#include <optional>
#include <vector>
#include "VisionIntegrationPolicy.h"
#include "HalconNode.h"
#include "ImageFrame.h"
#include "ProductionCapturePort.h"
#include "GlobalCameraManager.h"
#include <QStringList>
#include <QMutex>
#include <QRecursiveMutex>
#include <QPointer>   // AH7a：面板控件用 QPointer 防悬垂
#include <atomic>   // m_closing（P2-3 残留：关闭闸）

class QComboBox;

// MVS SDK 真实头文件（CMake 已添加 D:/MVS/Development/Includes 为包含路径）
#include "MvCameraControl.h"

class FrameBufferPool;

class MvsImageSourceNode : public HalconNode, public IGlobalCameraFrameSink
{
    Q_OBJECT

public:
    enum SourceType {
        LOCAL_FILE = 0,
        CAMERA = 1
    };

    enum TriggerMode {
        SOFTWARE_TRIGGER = 0,
        HARDWARE_TRIGGER = 1,
        FREE_RUN = 2
    };

    explicit MvsImageSourceNode(QObject *parent = nullptr);
    ~MvsImageSourceNode();

    // --- 基类虚函数重写 ---
    void init() override;
    void run(bool autoSwitch = true) override;
    bool process() override;
    void drawResult() override;
    void setParam(const QString &key, const QVariant &value) override;
    QVariant getParam(const QString &key) const override;
    QJsonObject toJson() const override;
    void fromJson(const QJsonObject &json) override;
    QWidget *createParamPanel() override;
    void updateParamPanel(QWidget *panel) override;
    void displayImage() override;

    // 名/类型/执行（隐藏基类同名非虚函数，用于返回特定信息）
    QString name() const;
    NodeBase::NodeType type() const;
    bool execute();

    /// 工业相机图像源：硬触发模式下作为流程的触发帧门控
    bool isCameraSource() const override { return true; }

    // 相机相关方法
    QStringList detectCamerasInThread();
    QString getSelectedCamera();
    void setSelectedCamera(const QString &camera);
    bool isCameraOpen();
    void openCameraInThread();
    void applyCameraParams();
    void applyCameraParamsInThread();
    /// 按本节点触发模式配置相机寄存器（TriggerMode/TriggerSource），本地相机打开后调用
    void applyTriggerConfig();
    /// FlowMode（0=连续 1=软触发 2=硬触发）→ 相机触发模式；越界按自由运行。
    static TriggerMode triggerModeForFlowMode(int flowMode);
    /// 本轮实际生效的触发模式：followFlowMode=true 时跟随流程运行模式（推荐/新方案默认），
    /// false 时保持节点自身 triggerMode（兼容旧方案：旧方案没有 followFlowMode 键，
    /// 载入后不再被工具栏 FlowMode 改写）。静态纯函数，供离线单测钉住兼容口径。
    static TriggerMode resolveEffectiveTrigger(int flowMode, TriggerMode nodeMode,
                                               bool followFlowMode);
    /// 按流程运行模式同步相机触发模式（工具栏切换 FlowMode 时调用）；相机已开则立即改寄存器。
    /// followFlowMode=false 的节点不被改写（节点自身触发模式为权威）。
    void syncTriggerModeFromFlowMode(int flowMode);
    /// 把 MVS 帧缓冲按像素格式构造成 cv::Mat；未知格式显式失败（不再按 Mono8 后备解释）。
    /// 返回 false 时 why 给出格式码与支持列表。静态纯函数，供离线单测钉住格式映射。
    static bool buildFrameMatFromPixelType(unsigned int pixelType, int width, int height,
                                           const unsigned char *data, cv::Mat *out,
                                           QString *why);
    /// 把一帧 SDK 缓冲映射成生产 FIFO 帧（sequence=SDK 帧号、像素格式、主机时间戳、自有字节副本）。
    /// 未知像素格式/尺寸无效/帧长度不足返回 false 并给出可读原因。静态纯函数，供离线单测钉住映射。
    static bool buildProductionFrame(unsigned int pixelType, int width, int height,
                                     const unsigned char *data, quint64 frameNumber,
                                     qint64 hostTimestampMs, quint64 frameLen,
                                     ProductionFrame *out, QString *why);
    /// WS-20：把生产帧的自有字节零拷贝包装成 cv::Mat（不复制像素；缓冲随 Mat 生命周期存活，
    /// 池化缓冲在最后一个引用释放时归还）。RGB8_Packed 已在入队时转成 BGR。
    static bool wrapProductionFrame(const ProductionFrame &frame, cv::Mat *out, QString *why);
    /// WS-20：从帧缓冲池取复用缓冲并写入一帧（只复制一次；缓冲随帧/Mat 生命周期归还池）。
    bool buildProductionFramePooled(unsigned int pixelType, int width, int height,
                                    const unsigned char *data, quint64 frameNumber,
                                    qint64 hostTimestampMs, quint64 frameLen,
                                    ProductionFrame *out, QString *why);
    /// 硬触发同步取图的等待结果（WS-18）。
    enum class HardwareWaitOutcome {
        Frame,       ///< 取到一帧（SDK 返回 MV_OK）
        Cancelled,   ///< 流程已停止：退出等待，不走重连
        HandleLost,  ///< 句柄已被拆除：不再等待
        Failed,      ///< 非超时错误（断线、句柄异常等）：交给调用方走重连
    };
    /// 硬触发同步取图的等待循环（WS-18）；静态纯函数，公开供离线单测模拟取图。
    /// grabOnce 调一次 SDK 取帧并返回错误码，返回空表示句柄已失效；noDataCode（超时，尚未触发）
    /// 时继续等，其它非 okCode 的码立即返回 Failed；cancelled 为真时返回 Cancelled。
    /// lastRet 回填最后一次 SDK 返回码，可为 nullptr。
    static HardwareWaitOutcome waitHardwareFrame(const std::function<std::optional<int>()> &grabOnce,
                                                 const std::function<bool()> &cancelled,
                                                 int okCode, int noDataCode, int *lastRet);
    /// OP-040 SDK 回调入口（回调线程调用；公开供离线单测直接驱动）：把借来的 SDK 缓冲
    /// 复制成自有 ProductionFrame 并入队 m_ingressQueue；无效帧只计数不入队。
    void onSdkFrame(const unsigned char *pData, const MV_FRAME_OUT_INFO_EX *pFrameInfo);
    /// IGlobalCameraFrameSink：由 GlobalCameraManager 按租约 owner / 最近持有者单播的全局相机回调帧。
    void onGlobalFrame(const QString &cameraName, const GlobalCameraFrame &frame) override;
    /// 回调入口队列统计快照（诊断/测试用）。
    ProductionFrameQueue::Stats ingressQueueStats() const;
    void readGlobalCamerasInThread();

    // 文件路径设置
    void setFilePath(const QString &path);
    QString getFilePath() const;

    // ---- 本地图像序列接口：MainWindow 本地图区驱动 MVS 本地文件模式的唯一契约 ----
    QStringList localImageFiles() const;
    bool isLocalFolderMode() const;
    int currentLocalImageIndex() const;
    void setLocalImageIndex(int index);
    void clearLocalImages();
    bool addLocalImageFiles(const QStringList &files);
    /// AH6h：把打包器改写后的清单整体写回（保持 LOCAL_FILE + 清单形态，filePath 留空）
    bool setLocalImageFiles(const QStringList &files);
    bool isLocalFileSource() const;

    /// 本地序列接口：指定某张执行（缩略图点选/上一张/下一张/首张/全部）——本轮读完不自动前进。
    /// 一次性标志，loadImageFromFile 消费后自动恢复允许；不影响流程正常轮的前进语义。
    void setAdvanceThisRound(bool enabled);

    // 全局相机
    QStringList getAvailableCameras();
    QStringList getGlobalCameras();
    QString getGlobalCameraName();
    void setGlobalCameraName(const QString &name);
    Q_INVOKABLE void updateGlobalCameras(const QStringList &cameraNames);

    /// 刷新像素格式控件的可用状态（连续模式/运行中时禁用）
    void refreshPixelFormatEnabled();

    /// 关闭相机（同时释放 MVS SDK 资源）
    void closeCamera();
    /// 是否正在关闭（P2-3 残留）：后台任务据此在碰句柄前退让
    bool isClosing() const { return m_closing.load(std::memory_order_relaxed); }

signals:
    void imageAcquired(); // 移除了 Halcon 图像参数
    /// 本地图像切换后通知 UI 重建缩略图（对齐 ImageReadNode::thumbnailUpdated）
    void thumbnailUpdated();
    void cameraStatusChanged(bool opened);
    void globalCamerasUpdated(const QStringList &cameraNames);
    void paramChanged(const QString &name, const QVariant &value);
    void logMessage(const QString &message);
    /// 参数已通过后台线程成功应用到相机，UI 可清除脏标记
    void paramsApplied();
    /// 参数应用失败，附带失败原因
    void paramsApplyFailed(const QString &reason);

private:
    // 关于"单源收口"（S1 残留专项）：本节点**刻意不做**参数表单源化，理由已核实（非省略）：
    //  · 全部成员由本类的 QRecursiveMutex m_mutex 保护——setParam/getParam/toJson/fromJson 及内部
    //    方法一律先加锁（本文件 34 处锁操作；同族 HalconImageSourceNode 23 处）→ 不存在已收口的
    //    11 类"无锁成员镜像"那种跨线程竞态，本次专项要消灭的隐患在这里本来就不存在；
    //  · 这些成员同时是**硬件寄存器缓存**：readCameraParams() 把设备实际值写回 exposure/gain/
    //    frameRate/pixelFormat，applyCameraParamsInThread() 又据此写设备，openCameraInThread()/
    //    applyTriggerConfig()/grabImage() 直接读成员。改成"参数表唯一来源"等于重写相机 SDK
    //    交互路径，而 CI 无相机、无法验证 → 收益为负、风险不可测；
    //  · 若确需统一，应作为独立立项（要求硬件在环测试），不要顺手改。
    // 图像源参数
    SourceType m_sourceType;
    QString m_filePath;
    bool m_isDirectory;
    int m_currentImageIndex;
    QStringList m_imageFiles;
    /// 本地序列：自动切换（每轮读下一张，循环）、mono8 转换、当前显示索引、图名
    bool m_autoSwitch = false;
    /// 本轮是否允许自动前进（run(false) 用于缩略图点选，只读当前张）
    bool m_allowAutoAdvance = true;
    bool m_mono8Mode = false;
    int m_displayImageIndex = -1;
    QString m_imageName;

    // 相机参数
    QString m_cameraName;
    QString m_globalCameraName; // 全局相机名称（Camera1～Camera8 等）
    /// 本算子实例在 GlobalCameraManager 中的占用 ID（支持多实例共用一个全局相机名）
    QString m_cameraConsumerId;
    TriggerMode m_triggerMode;
    /// 是否跟随流程运行模式（FlowMode）决定相机触发模式；旧方案 fromJson 缺键时置 false。
    bool m_followFlowMode = true;
    /// 采集模式：0=同步拉帧（GetOneFrameTimeout），1=SDK 回调入队（本地与全局相机；新节点默认 1，
    /// 旧方案缺键默认 0）。
    int m_acquisitionMode = 1;
    double m_exposureTime;
    double m_gain;
    double m_frameRate;
    QString m_pixelFormat; // 像素格式（输入参数）

    // 相机状态
    bool m_cameraOpened;
    void* m_hCamera;
    /// 关闭闸（P2-3 残留）：closeCamera 置位后，排队/新到的任务不再碰句柄
    std::atomic<bool> m_closing{false};
    /// 单帧取图缓冲大小（按相机 PayloadSize 动态分配，避免高分辨率相机缓冲不足）
    unsigned int m_payloadSize = 10 * 1024 * 1024;
    /// 取图缓冲复用（r19 P2）：避免每帧 10MB 清零 + 分配；只在容量不足时扩容
    std::vector<unsigned char> m_frameBuffer;
    /// AH7i：两个 executor 并发跑同一节点时保护缓冲扩容，避免 vector 并发 resize 堆破坏。
    /// 用递归锁是因为取图失败自动重连会递归调用 grabImage()。
    QRecursiveMutex m_frameBufferMutex;
    bool m_isDetectingCameras;
    /// 连续取图失败次数（用于自动重连判断）
    int m_consecutiveGrabFailures = 0;
    /// 上次自动重连时间戳（节流，避免频繁重连）
    qint64 m_lastReconnectMs = 0;
    /// 最近一次取图失败的具体原因（如未知像素格式）；空 = 用通用取图失败文案。受 m_mutex 保护。
    QString m_lastGrabError;
    /// 已写入相机的触发模式（用于运行模式切换时判断是否需要重配寄存器）。受 m_mutex 保护。
    TriggerMode m_appliedTriggerMode = FREE_RUN;
    bool m_triggerConfigApplied = false;
    /// OP-040 回调采集入口队列（容量 8）：SDK 回调线程 push 自有字节副本，轮内 waitTake/waitLatest 取帧。
    ProductionFrameQueue m_ingressQueue{8};
    /// 回调是否已注册到当前句柄（仅回调模式；原子量供取图线程/回调线程/关闭路径读取）。
    std::atomic<bool> m_callbackRegistered{false};
    /// 在飞 SDK 回调数：关闭时先停采集再等它归零才拆句柄（OP-040 关闭排空顺序）。
    std::atomic<int> m_callbacksInFlight{0};
    /// 回调入口无效帧计数（像素格式不支持/长度不足等）：回调线程递增，触发模式轮内上报判红。
    std::atomic<quint64> m_ingressInvalidFrames{0};
    /// 回调注册失败的句柄：同一句柄不反复 Stop/Start 重试，直接回退同步拉帧。
    std::atomic<void *> m_callbackFailedHandle{nullptr};
    /// SDK 回调帧摄取（本地与全局相机共用）：映射像素格式、复制自有字节并入 m_ingressQueue。
    void ingestFrameData(const unsigned char *pData, unsigned int pixelType,
                         int width, int height, quint64 frameNumber,
                         qint64 hostTimestampMs, unsigned int frameLen);
    /// WS-20：帧缓冲池（回调线程取缓冲、帧最后一个引用释放时归还；上限 4 块）。
    std::shared_ptr<FrameBufferPool> m_framePool;

    // 图像信息
    int m_imageWidth; // 图像宽度（输入参数）
    int m_imageHeight; // 图像高度（输入参数）
    ImageFrame m_outputImage;
    
    // 输出参数
    int m_outputImageWidth; // 输出图像宽度
    int m_outputImageHeight; // 输出图像高度
    QString m_outputPixelFormat; // 输出像素格式

    // 输入参数
    bool m_inputTrigger;
    double m_inputExposure;
    double m_inputGain;

    // 线程安全 — 用可重入互斥锁，防止同一线程嵌套持锁导致死锁
    mutable QRecursiveMutex m_mutex;

    // 像素格式控件指针（仅UI线程访问）
    /// AH7a：面板 QWidget WA_DeleteOnClose 销毁后该指针会悬垂；QPointer 自动置空。
    QPointer<QComboBox> m_pixelFormatCombo;

    // 刷新像素格式下拉列表（基于当前绑定的全局相机）
    void refreshPixelFormatCombo();

    // 私有方法
    bool openCamera();
    /// 把指定触发模式写入相机寄存器（TriggerMode/TriggerSource）并清掉切换前的残留帧。
    void applyTriggerConfigFor(TriggerMode mode);
    /// SDK 回调静态跳板（pUser = this）→ onSdkFrame。
    static void __stdcall sdkFrameCallback(unsigned char *pData, MV_FRAME_OUT_INFO_EX *pFrameInfo,
                                           void *pUser);
    /// 确保当前句柄已注册 SDK 图像回调（已打开相机切到回调模式时 StopGrabbing→注册→StartGrabbing）；
    /// 注册失败记录 m_callbackFailedHandle 并返回 false（调用方回退同步拉帧）。
    bool ensureCallbackRegistered(void *hCamera);
    /// 切回同步拉帧时注销已注册的回调（StopGrabbing→等在飞回调→注销→StartGrabbing），
    /// 避免 SDK 回调模式与 GetOneFrameTimeout 混用。
    bool ensureCallbackUnregistered(void *hCamera);
    bool grabImage();
    bool loadImageFromFile();
    /// 失败轮统一清场（调用方须持 m_mutex）：写原因/状态并清输出与派生结果字段，
    /// 防止上一轮图像/尺寸/文件名在失败轮残留。
    bool failLocked(const QString &why);
    /// 成功轮统一复位状态（调用方须持 m_mutex）：恢复绿灯并清掉上一轮原因。
    void markSuccessLocked();
    void updateOutputInfo();
    void updateImageFiles();
    void readCameraParams();
    /// 取图失败时尝试自动重连（节流 3s，最多连续重连 3 次）
    bool tryAutoReconnect();
    /// 当前轮次的生产采集帧发布面（无轮次身份或未注入端口时为空：局部/手工执行不进入生产结算）。
    std::shared_ptr<vfp::domain::IProductionFrameSink> productionFrameSink() const;
    /// 生产采集通道标识：全局相机名优先，其次本地相机名，最后本节点消费者 ID。
    QString productionCameraId() const;
};

#endif // MVSIMAGESOURCENODE_H
