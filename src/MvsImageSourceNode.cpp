#include "MvsImageSourceNode.h"
#include "DataObject.h"
#include "GlobalCameraManager.h"
#include "GlobalCameraDialog.h"
#include "CameraTaskLedger.h"   // P2-3：相机线程池任务的在飞账
#include "ProjectPaths.h"   // 179 行：目录快照位执行锚定方案目录
#include "ImageFileFilter.h"
#include "PureOperators.h"
#include "VmSharedText.h"
#include <QDebug>
#include <QDir>
#include <QThread>
#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QCheckBox>
#include <QComboBox>
#include <QPushButton>
#include <QFileDialog>
#include <QMessageBox>
#include <QThreadPool>
#include <QTimer>
#include <QGroupBox>
#include <QApplication>
#include <QPointer>
#include <QDateTime>
#include "AppLog.h"
#include "VisionWorkbenchStyle.h"
#include <vector>
#include <limits>
#include <QFileInfo>
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "OpencvUtil.h"
#include <opencv2/imgproc.hpp>
#include <cstring>
#include <memory>

/// WS-20：相机帧缓冲池。回调线程取空闲缓冲复用（无空闲则新建），帧的最后一个引用
/// 释放时由自定义 deleter 归还；池由 shared_ptr 保活（帧可晚于节点析构）。
class FrameBufferPool : public std::enable_shared_from_this<FrameBufferPool>
{
public:
    static constexpr int kMaxPooled = 4;

    std::shared_ptr<QByteArray> acquire(int size)
    {
        QByteArray buffer;
        {
            QMutexLocker locker(&m_mutex);
            for (int i = 0; i < m_free.size(); ++i) {
                if (m_free.at(i).capacity() >= size) {
                    buffer = m_free.takeAt(i);
                    break;
                }
            }
        }
        if (buffer.isNull())
            buffer = QByteArray(size, Qt::Uninitialized);
        else
            buffer.resize(size);   // 容量足够时不重新分配
        std::shared_ptr<FrameBufferPool> self = shared_from_this();
        return std::shared_ptr<QByteArray>(new QByteArray(std::move(buffer)),
                                           [self](QByteArray *p) {
                                               self->giveBack(std::move(*p));
                                               delete p;
                                           });
    }

    void giveBack(QByteArray &&buffer)
    {
        QMutexLocker locker(&m_mutex);
        if (!buffer.isNull() && m_free.size() < kMaxPooled)
            m_free.append(std::move(buffer));
    }

    int freeCount() const
    {
        QMutexLocker locker(&m_mutex);
        return static_cast<int>(m_free.size());
    }

private:
    mutable QMutex m_mutex;
    QList<QByteArray> m_free;
};

namespace {

/// WS-20：零拷贝帧缓冲 Mat 的分配器：只负责在最后一个 Mat 引用释放时归还缓冲所有者。
class FrameBufferMatAllocator final : public cv::MatAllocator
{
public:
    cv::UMatData *allocate(int, const int *, int, void *, size_t *, cv::AccessFlag,
                           cv::UMatUsageFlags) const override
    {
        return nullptr;
    }
    bool allocate(cv::UMatData *, cv::AccessFlag, cv::UMatUsageFlags) const override { return false; }
    void deallocate(cv::UMatData *u) const override
    {
        delete static_cast<std::shared_ptr<void> *>(u->userdata);
        delete u;
    }
};

/// 把自有字节零拷贝包装成 cv::Mat：Mat 的 UMatData 持有 owner，最后一个引用释放时归还。
cv::Mat wrapFrameBytes(const QByteArray &bytes, int rows, int cols, int type,
                       const std::shared_ptr<void> &owner)
{
    static FrameBufferMatAllocator allocator;
    cv::Mat m(rows, cols, type, const_cast<char *>(bytes.constData()));
    m.u = new cv::UMatData(&allocator);
    m.u->data = m.data;
    m.u->origdata = m.data;
    m.u->size = static_cast<size_t>(bytes.size());
    m.u->refcount = 1;
    m.u->urefcount = 0;
    m.u->flags = cv::UMatData::USER_ALLOCATED;
    m.u->userdata = new std::shared_ptr<void>(owner);
    m.allocator = &allocator;
    return m;
}

/// 像素格式 → 每帧字节数（未知格式/尺寸无效返回 false 并给原因）。
bool productionFrameBytesNeeded(unsigned int pixelType, int width, int height,
                                quint64 *requiredLen, QString *why)
{
    if (width <= 0 || height <= 0) {
        if (why)
            *why = QStringLiteral("相机帧缓冲为空或尺寸无效（%1×%2）").arg(width).arg(height);
        return false;
    }
    int bytesPerPixel = 0;
    switch (pixelType) {
    case PixelType_Gvsp_Mono8:
        bytesPerPixel = 1;
        break;
    case PixelType_Gvsp_Mono10:
    case PixelType_Gvsp_Mono12:
    case PixelType_Gvsp_Mono16:
        bytesPerPixel = 2;
        break;
    case PixelType_Gvsp_RGB8_Packed:
    case PixelType_Gvsp_BGR8_Packed:
        bytesPerPixel = 3;
        break;
    default:
        if (why) {
            *why = QStringLiteral(
                       "相机像素格式 0x%1 不受支持（仅支持 Mono8/Mono10/Mono12/Mono16/RGB8_Packed/"
                       "BGR8_Packed），不能进入生产帧队列")
                       .arg(QString::number(static_cast<int>(pixelType), 16));
        }
        return false;
    }
    const quint64 len = quint64(width) * quint64(height) * quint64(bytesPerPixel);
    if (len > static_cast<quint64>(std::numeric_limits<int>::max())) {
        if (why)
            *why = QStringLiteral("相机帧尺寸 %1×%2 超出生产帧缓冲上限").arg(width).arg(height);
        return false;
    }
    if (requiredLen)
        *requiredLen = len;
    return true;
}

/// WS-21：像素格式 → 有效位深（10/12 位相机图在 16 位容器里，显示/存图按有效位深换算）。
int validBitsForPixelType(unsigned int pixelType)
{
    switch (pixelType) {
    case PixelType_Gvsp_Mono8:
        return 8;
    case PixelType_Gvsp_Mono10:
        return 10;
    case PixelType_Gvsp_Mono12:
        return 12;
    case PixelType_Gvsp_Mono16:
        return 16;
    case PixelType_Gvsp_RGB8_Packed:
    case PixelType_Gvsp_BGR8_Packed:
        return 8;
    default:
        return 0;
    }
}

/// 把 SDK 缓冲一次拷进目标字节缓冲（RGB8_Packed 在这一次拷贝里完成 RGB→BGR）。
void fillProductionFrameBytes(unsigned int pixelType, int width, int height,
                              const unsigned char *data, quint64 requiredLen,
                              QByteArray *bytes)
{
    bytes->resize(static_cast<int>(requiredLen));
    if (pixelType == PixelType_Gvsp_RGB8_Packed) {
        const cv::Mat rgb(height, width, CV_8UC3, const_cast<unsigned char *>(data));
        cv::Mat bgr(height, width, CV_8UC3, reinterpret_cast<unsigned char *>(bytes->data()));
        cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
    } else if (requiredLen > 0) {
        std::memcpy(bytes->data(), data, static_cast<size_t>(requiredLen));
    }
}

} // namespace

// 后台线程类，用于执行相机操作
class CameraOperationTask : public QRunnable
{
public:
    enum OperationType {
        OpenCamera,
        ApplyParams,
        DetectCameras,
        ReadGlobalCameras
    };

    CameraOperationTask(MvsImageSourceNode *node, OperationType operation)
        : m_node(node), m_operation(operation)
    {
        // P2-3（2026-10-25 复核残留）：**入队即记账**，而不是等 run() 开始。
        // 只数"已进入 run()"的任务时，QThreadPool 里排队的任务不计入账：waitDrained 看到 0
        // 返回后、拆句柄之前，一个排队任务开始并复制到非空句柄 → 仍是 UAF 窗口。
        CameraTaskLedger::enter();
    }

    ~CameraOperationTask() override
    {
        CameraTaskLedger::leave();   // 与构造成对（QRunnable autoDelete，池子负责析构）
    }

    void run() override
    {
        if (!m_node) {
            return;
        }
        // 关闭闸（P2-3 残留）：closeCamera 在等待排空前先置 closing；此后才启动的任务
        // 一律不碰句柄（它已入账，等它返回即可，绝不与拆句柄并发）。
        if (m_node->isClosing()) {
            VFP_DEBUG << "相机正在关闭，跳过本任务:" << int(m_operation);
            return;
        }
        switch (m_operation) {
        case OpenCamera:
            m_node->openCameraInThread();
            break;
        case ApplyParams:
            m_node->applyCameraParamsInThread();
            break;
        case DetectCameras:
            m_node->detectCamerasInThread();
            break;
        case ReadGlobalCameras:
            m_node->readGlobalCamerasInThread();
            break;
        }
    }

private:
    QPointer<MvsImageSourceNode> m_node;
    OperationType m_operation;
};

MvsImageSourceNode::MvsImageSourceNode(QObject *parent) : HalconNode(parent)
    , m_sourceType(CAMERA)
    , m_filePath("")
    , m_isDirectory(false)
    , m_currentImageIndex(0)
    , m_cameraName("")
    , m_globalCameraName("")
    , m_triggerMode(FREE_RUN)
    , m_followFlowMode(true)
    , m_acquisitionMode(1)
    , m_exposureTime(10000.0)
    , m_gain(0.0)
    , m_frameRate(30.0)
    , m_pixelFormat("Mono8")
    , m_cameraOpened(false)
    , m_hCamera(nullptr)
    , m_isDetectingCameras(false)
    , m_imageWidth(0)
    , m_imageHeight(0)
    , m_outputImageWidth(0)
    , m_outputImageHeight(0)
    , m_outputPixelFormat("Mono8")
    , m_inputTrigger(false)
    , m_inputExposure(0.0)
    , m_inputGain(0.0)
    , m_cameraConsumerId(QStringLiteral("mvs_%1").arg(
          reinterpret_cast<quintptr>(this), QT_POINTER_SIZE * 2, 16, QLatin1Char('0')))
{
    m_framePool = std::make_shared<FrameBufferPool>();
    setName(QStringLiteral("MVS\u56FE\u50CF\u6E90"));
    m_type = IMAGE_ACQUISITION;
    addOutputPort(QStringLiteral("\u8F93\u51FA\u56FE\u50CF"));
    // init() 由 FlowScene::createNode 统一调用，避免重复初始化
}

MvsImageSourceNode::~MvsImageSourceNode()
{
    closeCamera();
    
    // 标记相机为未使用
    if (!m_globalCameraName.isEmpty()) {
        GlobalCameraManager::instance()->markCameraUnused(m_globalCameraName, m_cameraConsumerId);
    }
    
    // 释放本地相机的 MVS SDK 资源，全局相机由GlobalCameraManager管理
    if (m_hCamera && m_globalCameraName.isEmpty()) {
        // 关闭排空超时（句柄留给进程退出回收）时仍要撤掉回调、停流、关闭入口队列并
        // 尽量等在飞回调归零：否则泄漏句柄上的 SDK 回调会在本节点析构后继续以 this
        // 为 pUser 触发（UAF）。
        QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(m_hCamera));
        if (m_callbackRegistered.exchange(false, std::memory_order_acq_rel))
            MV_CC_RegisterImageCallBackEx(m_hCamera, nullptr, nullptr);
        MV_CC_StopGrabbing(m_hCamera);
        for (int waited = 0;
             m_callbacksInFlight.load(std::memory_order_acquire) > 0 && waited < 2000;
             waited += 10) {
            QThread::msleep(10);
        }
        m_ingressQueue.close();
        if (m_callbacksInFlight.load(std::memory_order_acquire) > 0)
            VFP_DEBUG << "析构时 SDK 回调仍未归零（等待 2000 ms 超时）";
        VFP_DEBUG << "Releasing local camera MVS SDK resources";
        m_hCamera = nullptr;
    }
}

void MvsImageSourceNode::init()
{
    connect(GlobalCameraManager::instance(), &GlobalCameraManager::cameraChanged,
            this, [=](const QString &cameraName, const QString &deviceName) {
        QMutexLocker locker(&m_mutex);
        if (m_globalCameraName == cameraName) {
            // 解绑（deviceName 空）与改绑（非空）都会让缓存句柄失效——改绑后
            // process() 会重新 getCameraHandle，留着旧句柄就是悬垂值。
            m_cameraOpened = false;
            m_hCamera = nullptr;
            m_callbackRegistered.store(false, std::memory_order_release);
            emit cameraStatusChanged(false);
        }
    }, Qt::QueuedConnection);

    // 不需要在这里读取全局相机列表，因为 createParamPanel 会调用
}

void MvsImageSourceNode::readGlobalCamerasInThread()
{
    try {
        // 获取全局相机列表
        GlobalCameraManager *manager = GlobalCameraManager::instance();
        auto cameras = manager->cameras();
        QStringList cameraNames;
        
        // 构建相机列表
        for (auto it = cameras.cbegin(); it != cameras.cend(); ++it) {
            cameraNames.append(it.key());
        }
        
        // 处理全局相机列表，移除未绑定的相机
        QStringList boundCameras;
        for (const auto &cameraName : cameraNames) {
            if (manager->isCameraBound(cameraName)) {
                boundCameras.append(cameraName);
            }
        }
        
        VFP_DEBUG << "readGlobalCamerasInThread 找到" << boundCameras.size() << "个已绑定相机";
        
        // 在主线程中更新UI
        QMetaObject::invokeMethod(this, [=]() {
            updateGlobalCameras(boundCameras);
        }, Qt::QueuedConnection);
        
    } catch (const std::exception& e) {
        VFP_DEBUG << "readGlobalCamerasInThread exception:" << e.what();
    } catch (...) {
        VFP_DEBUG << "readGlobalCamerasInThread unknown exception";
    }
}

void MvsImageSourceNode::setParam(const QString &key, const QVariant &value)
{
    // 切全局相机要先把旧句柄关掉（r19 P2）：原来只置 nullptr，旧句柄既不 StopGrabbing
    // 也不销毁，SDK 侧成了"没人拥有却还在采集"的幽灵。closeCamera() 自己会取 m_mutex，
    // 所以必须在下面这把锁**之前**做，否则自锁。
    if (key == QStringLiteral("globalCameraName")) {
        const QString next = value.toString().trimmed();
        QString oldGlobal;
        bool wasOpen = false;
        void *oldHandle = nullptr;
        {
            QMutexLocker locker(&m_mutex);
            oldGlobal = m_globalCameraName;
            wasOpen = m_cameraOpened;
            oldHandle = m_hCamera;
        }
        // K/M 复核：原先在锁外读这三个成员并与执行线程取图并发，构成数据竞争；
        // closeCamera() 自己取 m_mutex，必须先在锁内快照、解锁后再调用。
        if (next != oldGlobal && (wasOpen || oldHandle))
            closeCamera();
    }
    QMutexLocker locker(&m_mutex);
    VFP_DEBUG << "MvsImageSourceNode::setParam key=" << key << "value=" << value;
    
    if (key == "sourceType") {
        const SourceType next = static_cast<SourceType>(value.toInt());
        if (next != m_sourceType) {
            m_sourceType = next;
            // P10 复核：切源必须清理上一源的派生缓存。原只置 m_isDirectory，切到相机再切回
            // 本地且 filePath 为空时，updateImageFiles 早退、旧 m_imageFiles 残留被继续读取。
            m_imageFiles.clear();
            m_filePath.clear();
            m_isDirectory = (m_sourceType == LOCAL_FILE);
            m_currentImageIndex = 0;
            updateImageFiles();
        }
    } else if (key == "cameraName") {
        m_cameraName = value.toString();
    } else if (key == "globalCameraName") {
        QString oldGlobal = m_globalCameraName;
        m_globalCameraName = value.toString();
        
        // 如果旧的全局相机名非空且与新的不同，标记旧相机为未使用
        if (!oldGlobal.isEmpty() && oldGlobal != m_globalCameraName) {
            GlobalCameraManager::instance()->markCameraUnused(oldGlobal, m_cameraConsumerId);
        }
        
        // 如果新的全局相机名非空，标记新相机为已使用
        if (!m_globalCameraName.isEmpty()) {
            GlobalCameraManager::instance()->markCameraUsed(m_globalCameraName, m_cameraConsumerId);
        }
        
        // 重置打开状态，下次process会重新尝试打开
        m_cameraOpened = false;
        m_hCamera = nullptr;
        m_callbackRegistered.store(false, std::memory_order_release);
    } else if (key == "exposureTime") {
        m_exposureTime = value.toDouble();
    } else if (key == "gain") {
        m_gain = value.toDouble();
    } else if (key == "frameRate") {
        m_frameRate = value.toDouble();
    } else if (key == "pixelFormat") {
        m_pixelFormat = value.toString();
    } else if (key == "triggerMode") {
        m_triggerMode = static_cast<TriggerMode>(value.toInt());
    } else if (key == "followFlowMode") {
        m_followFlowMode = value.toBool();
    } else if (key == "acquisitionMode") {
        m_acquisitionMode = value.toInt() == 1 ? 1 : 0;
    } else if (key == "filePath") {
        m_filePath = value.toString().trimmed();
        // P10 补齐：写文件路径即视为选择"本地文件"图像源（与 ImageReadNode 行为等价——
        // 它的 filePath 就是输入），否则默认 CAMERA 会忽略路径去等相机，流程读不到图。
        m_sourceType = LOCAL_FILE;
        m_isDirectory = true;
        m_currentImageIndex = 0;
        // AH6a：空路径必须清空旧清单——updateImageFiles 对空路径早退，
        // 不清会让"已清空"的路径仍按上一批图继续读（219-220 行注释点名的危害）。
        if (m_filePath.isEmpty())
            m_imageFiles.clear();
        updateImageFiles();
    } else if (key == "imageWidth") {
        m_imageWidth = value.toInt();
    } else if (key == "imageHeight") {
        m_imageHeight = value.toInt();
    } else if (key == "autoSwitch") {
        m_autoSwitch = value.toBool();
    } else if (key == "mono8Mode") {
        m_mono8Mode = value.toBool();
    } else {
        // P10 修复：lastError/moduleStatus/结果字段等公共键不在本类的硬件缓存分支内，
        // 必须落进基类 m_params——否则 NodeBase::execute() 的异常兜底写入、
        // FlowExecutor 的原因键枚举都取不到。基类 setParam 只写表不发信号，不重复 emit。
        HalconNode::setParam(key, value);
    }

    emit paramChanged(key, value);
    // AH6b：路径/源类型变化会重建图清单，必须通知主窗口本地图区刷新，
    // 否则列表/索引标签仍是上一批图（面板浏览换目录或脚本改路径都踩到）。
    if (key == QStringLiteral("filePath") || key == QStringLiteral("sourceType"))
        emit thumbnailUpdated();
}

QVariant MvsImageSourceNode::getParam(const QString &key) const
{
    QMutexLocker locker(&m_mutex);
    
    if (key == "sourceType")
        return static_cast<int>(m_sourceType);
    if (key == "cameraName")
        return m_cameraName;
    if (key == "globalCameraName")
        return m_globalCameraName;
    if (key == "exposureTime")
        return m_exposureTime;
    if (key == "gain")
        return m_gain;
    if (key == "frameRate")
        return m_frameRate;
    if (key == "pixelFormat")
        return m_pixelFormat;
    if (key == "triggerMode")
        return static_cast<int>(m_triggerMode);
    if (key == "followFlowMode")
        return m_followFlowMode;
    if (key == "acquisitionMode")
        return m_acquisitionMode;
    if (key == "filePath")
        return m_filePath;
    if (key == "imageWidth")
        return m_imageWidth;
    if (key == "imageHeight")
        return m_imageHeight;
    if (key == "autoSwitch")
        return m_autoSwitch;
    if (key == "mono8Mode")
        return m_mono8Mode;
    // P10 补齐：结果字段回读（对齐 ImageReadNode，结果表/变量面板可引用）
    if (key == "outputImageWidth")
        return m_outputImageWidth;
    if (key == "outputImageHeight")
        return m_outputImageHeight;
    if (key == "outputPixelFormat")
        return m_outputPixelFormat;
    if (key == "imageName")
        return m_imageName;
    if (key == "localImageCount")
        return m_imageFiles.size();
    if (key == "currentLocalImageIndex")
        return m_currentImageIndex;
    
    // P10 修复：公共结果/原因键（lastError、moduleStatus 等）写入基类 m_params 后，
    // 本覆写此前一律 return QVariant()，导致 FlowExecutor 枚举 getAllParamNames() 取不到原因、
    // NodeBase::execute() 的 moduleStatus 判定与异常兜底同样读不到——回退基类让这些键可见。
    return HalconNode::getParam(key);
}

QJsonObject MvsImageSourceNode::toJson() const
{
    QMutexLocker locker(&m_mutex);
    QJsonObject json = HalconNode::toJson();
    json["sourceType"] = static_cast<int>(m_sourceType);
    json["cameraName"] = m_cameraName;
    json["globalCameraName"] = m_globalCameraName;
    json["exposureTime"] = m_exposureTime;
    json["gain"] = m_gain;
    json["frameRate"] = m_frameRate;
    json["pixelFormat"] = m_pixelFormat;
    json["triggerMode"] = static_cast<int>(m_triggerMode);
    json["followFlowMode"] = m_followFlowMode;
    json["acquisitionMode"] = m_acquisitionMode;
    json["filePath"] = m_filePath;
    json["imageWidth"] = m_imageWidth;
    json["imageHeight"] = m_imageHeight;
    json["autoSwitch"] = m_autoSwitch;
    json["mono8Mode"] = m_mono8Mode;
    // P10 补齐：本地多图清单/索引单独持久化（重开不丢选中项）
    if (m_sourceType == LOCAL_FILE && !m_imageFiles.isEmpty()) {
        QJsonArray files;
        for (const QString &f : m_imageFiles) {
            // P10 修复：方案目录内的图写相对形态，搬动方案目录后仍按新锚解析；
            // 目录外的绝对路径原样保留（既有 makeSchemeRelativeIfInside 口径）。
            // fromJson 已逐项 resolveExecutionPath，往返闭合。
            files.append(ProjectPaths::makeSchemeRelativeIfInside(
                ProjectPaths::currentSchemeFilePath(), f));
        }
        json["localImageFiles"] = files;
        json["localImageIndex"] = m_currentImageIndex;
    }
    return json;
}

void MvsImageSourceNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);
    QMutexLocker locker(&m_mutex);
    // P10：没有显式 sourceType 但有 filePath ⇒ 视为本地文件模式（ImageReadNode 等价语义）
    m_sourceType = json.contains("sourceType")
                       ? static_cast<SourceType>(json["sourceType"].toInt(static_cast<int>(CAMERA)))
                       : (json.contains("filePath") && !json["filePath"].toString().isEmpty()
                              ? LOCAL_FILE : CAMERA);
    m_cameraName = json["cameraName"].toString("");
    m_globalCameraName = json["globalCameraName"].toString("");
    m_exposureTime = json["exposureTime"].toDouble(10000.0);
    m_gain = json["gain"].toDouble(0.0);
    m_frameRate = json["frameRate"].toDouble(30.0);
    m_pixelFormat = json["pixelFormat"].toString("Mono8");
    m_triggerMode = static_cast<TriggerMode>(json["triggerMode"].toInt(static_cast<int>(FREE_RUN)));
    // OP-040 兼容开关：旧方案没有 followFlowMode 键 → 保持节点自身触发模式（不跟随 FlowMode）；
    // 新方案显式写入 true/false。acquisitionMode 旧方案缺键保持 0（同步拉帧，不静默改旧工程行为）；
    // 新节点构造默认 1（回调入队），toJson 显式写入后新方案按显式值恢复。
    m_followFlowMode = json.contains("followFlowMode") ? json["followFlowMode"].toBool(true) : false;
    m_acquisitionMode = json["acquisitionMode"].toInt(0) == 1 ? 1 : 0;
    m_filePath = json["filePath"].toString("");
    m_imageWidth = json["imageWidth"].toInt(0);
    m_imageHeight = json["imageHeight"].toInt(0);
    m_autoSwitch = json["autoSwitch"].toBool(false);
    m_mono8Mode = json["mono8Mode"].toBool(false);
    /// 179 行：目录/相机形态随 sourceType 还原，随后刷新快照列表——
    /// 相对目录形态在此经 ProjectPaths 按方案目录解析（updateImageFiles 内）。
    m_isDirectory = (m_sourceType != CAMERA);
    updateImageFiles();
    // P10 补齐：优先恢复持久化的多图清单与索引（来自 addLocalImageFiles 多选），
    // 没有清单时退回上面的目录快照。
    if (json.contains("localImageFiles") && json["localImageFiles"].isArray()) {
        QJsonArray arr = json["localImageFiles"].toArray();
        QStringList restored;
        for (const QJsonValue &v : arr) {
            const QString f = v.toString();
            if (!f.isEmpty())
                restored.append(ProjectPaths::resolveExecutionPath(f));
        }
        if (!restored.isEmpty())
            m_imageFiles = restored;
    }
    m_currentImageIndex = json["localImageIndex"].toInt(0);
    if (!m_imageFiles.isEmpty())
        m_currentImageIndex = qBound(0, m_currentImageIndex, m_imageFiles.size() - 1);

    // 如果加载的全局相机名非空，标记占用
    if (!m_globalCameraName.isEmpty()) {
        GlobalCameraManager::instance()->markCameraUsed(m_globalCameraName, m_cameraConsumerId);
    }
}

void MvsImageSourceNode::markSuccessLocked()
{
    m_executionSuccess = true;
    m_params[QStringLiteral("moduleStatus")] = true;
    m_params.remove(QStringLiteral("lastError"));
}

bool MvsImageSourceNode::failLocked(const QString &why)
{
    m_executionSuccess = false;
    m_params[QStringLiteral("moduleStatus")] = false;
    m_params[QStringLiteral("lastError")] = why;
    // AH6c：一次性"本轮不前进"标志必须在失败轮也复位，
    // 否则本地图区点选失败后，后续连续轮会永远少前进一张。
    m_allowAutoAdvance = true;
    // 失败轮不得把上一轮图像、尺寸、像素格式或文件名留在输出端口/结果字段里。
    m_outputImage.Clear();
    m_outputImageWidth = 0;
    m_outputImageHeight = 0;
    m_outputPixelFormat.clear();
    m_imageName.clear();
    clearAllOutputData();
    return false;
}

void MvsImageSourceNode::drawResult()
{
    // 在图像显示控件上绘制结果
    displayImage();
}

void MvsImageSourceNode::displayImage()
{
    VFP_DEBUG << "MvsImageSourceNode::displayImage";
}

void MvsImageSourceNode::run(bool autoSwitch)
{
    try {
        // 执行图像采集逻辑
        VFP_DEBUG << "开始执行MVS图像源节点";
        // P10 补齐：run(false) 用于缩略图点选/运行选中，本轮不自动前进
        SourceType sourceType;
        bool hasCamera;
        {
            // AH7c：sourceType/cameraName 由 GUI 线程 setParam 写（214 行持锁），
            // 这里必须同一临界区快照，否则隐式共享 QString 的并发读/写是 UB。
            QMutexLocker locker(&m_mutex);
            m_allowAutoAdvance = autoSwitch;
            sourceType = m_sourceType;
            hasCamera = !m_cameraName.isEmpty() || !m_globalCameraName.isEmpty();
        }

        if (sourceType == CAMERA) {
            if (!hasCamera) {
                // 直接 run() 不经过 execute() 的失败收口：未选相机同样是失败轮，
                // 必须显式判红写原因并清掉上一轮输出，不能静默保留旧图。
                VFP_DEBUG << "未选择相机源，跳过执行";
                QMutexLocker locker(&m_mutex);
                failLocked(QStringLiteral("未选择相机源（本地相机与全局相机均未设置）"));
                return;
            }
            
            // 尝试打开相机（如果尚未打开或未设置全局相机句柄）
            {
                QMutexLocker locker(&m_mutex);
                if (!m_cameraOpened || (m_globalCameraName.isEmpty() && !m_hCamera)) {
                    locker.unlock();
                    openCamera();
                }
            }
            
            // 执行图像采集
            process();
        } else if (sourceType == LOCAL_FILE) {
            process();
        } else {
            QMutexLocker locker(&m_mutex);
            failLocked(QStringLiteral("未知图像源类型：%1").arg(static_cast<int>(sourceType)));
        }
    } catch (const std::exception &e) {
        VFP_DEBUG << "MvsImageSourceNode::run exception:" << e.what();
        QMutexLocker locker(&m_mutex);
        failLocked(QStringLiteral("图像源执行异常：%1").arg(QString::fromUtf8(e.what())));
    } catch (...) {
        VFP_DEBUG << "MvsImageSourceNode::run unknown exception";
        QMutexLocker locker(&m_mutex);
        failLocked(QStringLiteral("图像源执行异常（未知类型）"));
    }
}

bool MvsImageSourceNode::process()
{
    SourceType sourceType;
    {
        QMutexLocker locker(&m_mutex);
        VFP_DEBUG << "MvsImageSourceNode::process - 开始执行";
        sourceType = m_sourceType;
    }
    
    if (sourceType == LOCAL_FILE) {
        return loadImageFromFile();
    } else if (sourceType == CAMERA) {
        {
            QMutexLocker locker(&m_mutex);
            // 如果设置了全局相机，直接使用全局相机的句柄
            if (!m_globalCameraName.isEmpty()) {
                void* handle = GlobalCameraManager::instance()->getCameraHandle(m_globalCameraName);
                if (handle) {
                    m_hCamera = handle;
                    m_cameraOpened = true;
                } else {
                    VFP_DEBUG << "全局相机句柄无效:" << m_globalCameraName;
                    locker.unlock();
                    openCamera();
                    locker.relock();
                }
            }

            if (!m_cameraOpened || !m_hCamera) {
                VFP_DEBUG << "相机未打开，无法采集图像";
                return failLocked(QStringLiteral("相机未打开或未选择可用相机，无法采集图像"));
            }
        }

        const bool ret = grabImage();
        QMutexLocker locker(&m_mutex);
        if (!ret) {
            const QString why = m_lastGrabError;
            m_lastGrabError.clear();
            return failLocked(why.isEmpty()
                                  ? QStringLiteral("相机取图失败（设备未连接、取流超时或缓冲不可用）")
                                  : why);
        }
        // 取图成功：grabImage 已回写图像与尺寸/像素格式，这里统一恢复绿灯并清掉旧原因。
        markSuccessLocked();
        return true;
    }
    
    QMutexLocker locker(&m_mutex);
    return failLocked(QStringLiteral("未知图像源类型：%1").arg(static_cast<int>(sourceType)));
}

void MvsImageSourceNode::updateOutputInfo()
{
    // 如果正在运行，更新输出信息
    QMutexLocker locker(&m_mutex);
    
    if (!m_imageFiles.isEmpty() && m_currentImageIndex >= 0 && m_currentImageIndex < m_imageFiles.size()) {
        QFileInfo fileInfo(m_imageFiles[m_currentImageIndex]);
        if (m_outputImage.IsInitialized()) {
            m_outputImageWidth = m_outputImage.Width();
            m_outputImageHeight = m_outputImage.Height();
        }
    } else if (m_outputImage.IsInitialized()) {
        m_outputImageWidth = m_outputImage.Width();
        m_outputImageHeight = m_outputImage.Height();
    }

    // 确保输出端口数据有效
    if (!m_outputImage.IsInitialized()) {
        VFP_DEBUG << "输出图像未初始化";
    }
}

bool MvsImageSourceNode::buildFrameMatFromPixelType(unsigned int pixelType, int width, int height,
                                                    const unsigned char *data, cv::Mat *out,
                                                    QString *why)
{
    if (!out)
        return false;
    out->release();
    if (!data || width <= 0 || height <= 0) {
        if (why)
            *why = QStringLiteral("相机帧缓冲为空或尺寸无效（%1×%2）").arg(width).arg(height);
        return false;
    }
    unsigned char *bytes = const_cast<unsigned char *>(data);
    switch (pixelType) {
    case PixelType_Gvsp_Mono8:
        *out = cv::Mat(height, width, CV_8UC1, bytes).clone();
        return true;
    case PixelType_Gvsp_Mono10:
    case PixelType_Gvsp_Mono12:
    case PixelType_Gvsp_Mono16:
        *out = cv::Mat(height, width, CV_16UC1, bytes).clone();
        return true;
    case PixelType_Gvsp_RGB8_Packed: {
        const cv::Mat rgb(height, width, CV_8UC3, bytes);
        cv::cvtColor(rgb, *out, cv::COLOR_RGB2BGR);
        return true;
    }
    case PixelType_Gvsp_BGR8_Packed:
        *out = cv::Mat(height, width, CV_8UC3, bytes).clone();
        return true;
    default:
        if (why) {
            *why = QStringLiteral(
                       "相机像素格式 0x%1 不受支持（仅支持 Mono8/Mono10/Mono12/Mono16/RGB8_Packed/"
                       "BGR8_Packed），请在相机参数里改像素格式或先做格式转换")
                       .arg(QString::number(static_cast<int>(pixelType), 16));
        }
        return false;
    }
}

MvsImageSourceNode::HardwareWaitOutcome MvsImageSourceNode::waitHardwareFrame(
    const std::function<std::optional<int>()> &grabOnce,
    const std::function<bool()> &cancelled,
    int okCode, int noDataCode, int *lastRet)
{
    for (;;) {
        if (cancelled())
            return HardwareWaitOutcome::Cancelled;
        const std::optional<int> ret = grabOnce();
        if (!ret)
            return HardwareWaitOutcome::HandleLost;
        if (lastRet)
            *lastRet = *ret;
        if (*ret == okCode)
            return HardwareWaitOutcome::Frame;
        if (*ret != noDataCode)
            return HardwareWaitOutcome::Failed;
        // 超时（尚未触发）：继续等；每圈先看是否已停止
    }
}

bool MvsImageSourceNode::buildProductionFrame(unsigned int pixelType, int width, int height,
                                              const unsigned char *data, quint64 frameNumber,
                                              qint64 hostTimestampMs, quint64 frameLen,
                                              ProductionFrame *out, QString *why)
{
    if (!out)
        return false;
    *out = ProductionFrame();
    if (!data) {
        if (why)
            *why = QStringLiteral("相机帧缓冲为空或尺寸无效（%1×%2）").arg(width).arg(height);
        return false;
    }
    quint64 requiredLen = 0;
    if (!productionFrameBytesNeeded(pixelType, width, height, &requiredLen, why))
        return false;
    if (frameLen > 0 && frameLen < requiredLen) {
        if (why) {
            *why = QStringLiteral("相机帧长度 %1 小于 %2×%3 像素格式所需 %4 字节")
                       .arg(frameLen)
                       .arg(width)
                       .arg(height)
                       .arg(requiredLen);
        }
        return false;
    }
    QByteArray bytes;
    fillProductionFrameBytes(pixelType, width, height, data, requiredLen, &bytes);
    out->sequence = frameNumber;
    out->width = width;
    out->height = height;
    out->pixelType = static_cast<int>(pixelType);
    out->timestampMs = hostTimestampMs;
    out->bytes = bytes;
    return true;
}

bool MvsImageSourceNode::buildProductionFramePooled(unsigned int pixelType, int width, int height,
                                                    const unsigned char *data, quint64 frameNumber,
                                                    qint64 hostTimestampMs, quint64 frameLen,
                                                    ProductionFrame *out, QString *why)
{
    if (!out)
        return false;
    *out = ProductionFrame();
    if (!data) {
        if (why)
            *why = QStringLiteral("相机帧缓冲为空或尺寸无效（%1×%2）").arg(width).arg(height);
        return false;
    }
    quint64 requiredLen = 0;
    if (!productionFrameBytesNeeded(pixelType, width, height, &requiredLen, why))
        return false;
    if (frameLen > 0 && frameLen < requiredLen) {
        if (why) {
            *why = QStringLiteral("相机帧长度 %1 小于 %2×%3 像素格式所需 %4 字节")
                       .arg(frameLen)
                       .arg(width)
                       .arg(height)
                       .arg(requiredLen);
        }
        return false;
    }
    std::shared_ptr<QByteArray> holder = m_framePool->acquire(static_cast<int>(requiredLen));
    fillProductionFrameBytes(pixelType, width, height, data, requiredLen, holder.get());
    out->sequence = frameNumber;
    out->width = width;
    out->height = height;
    out->pixelType = static_cast<int>(pixelType);
    out->timestampMs = hostTimestampMs;
    out->bytes = *holder;          // QByteArray 隐式共享：只复制句柄，不复制像素
    out->bufferOwner = holder;     // 缓冲随帧/Mat 生命周期存活，最后一个引用释放时归还池
    return true;
}

bool MvsImageSourceNode::wrapProductionFrame(const ProductionFrame &frame, cv::Mat *out,
                                             QString *why)
{
    if (!out)
        return false;
    out->release();
    if (frame.bytes.isEmpty() || frame.width <= 0 || frame.height <= 0) {
        if (why)
            *why = QStringLiteral("相机帧缓冲为空或尺寸无效（%1×%2）").arg(frame.width).arg(frame.height);
        return false;
    }
    int type = 0;
    switch (frame.pixelType) {
    case PixelType_Gvsp_Mono8:
        type = CV_8UC1;
        break;
    case PixelType_Gvsp_Mono10:
    case PixelType_Gvsp_Mono12:
    case PixelType_Gvsp_Mono16:
        type = CV_16UC1;
        break;
    case PixelType_Gvsp_RGB8_Packed:
    case PixelType_Gvsp_BGR8_Packed:
        type = CV_8UC3;
        break;
    default:
        if (why) {
            *why = QStringLiteral(
                       "相机像素格式 0x%1 不受支持（仅支持 Mono8/Mono10/Mono12/Mono16/RGB8_Packed/"
                       "BGR8_Packed），请在相机参数里改像素格式或先做格式转换")
                       .arg(QString::number(static_cast<int>(frame.pixelType), 16));
        }
        return false;
    }
    const qsizetype required = qsizetype(frame.width) * qsizetype(frame.height)
        * qsizetype(CV_ELEM_SIZE(type));
    if (frame.bytes.size() < required) {
        if (why) {
            *why = QStringLiteral("相机帧长度 %1 小于 %2×%3 像素格式所需 %4 字节")
                       .arg(frame.bytes.size())
                       .arg(frame.width)
                       .arg(frame.height)
                       .arg(required);
        }
        return false;
    }
    // 池化帧带 bufferOwner；离线/测试帧没有所有者时用 QByteArray 隐式共享保活（不复制像素）。
    std::shared_ptr<void> owner = frame.bufferOwner;
    if (!owner)
        owner = std::make_shared<QByteArray>(frame.bytes);
    *out = wrapFrameBytes(frame.bytes, frame.height, frame.width, type, owner);
    return true;
}

std::shared_ptr<vfp::domain::IProductionFrameSink> MvsImageSourceNode::productionFrameSink() const
{
    auto ctx = ownerContext();
    if (!ctx)
        ctx = FlowExecutor::currentContext();
    if (!ctx || !ctx->roundIdentity().valid())
        return {};   // 局部/手工执行没有轮次身份，不进入生产采集结算
    std::shared_ptr<FlowExecutorToken> token = ownerToken();
    if (!token)
        return {};
    FlowExecutor *ex = token->executor();
    if (!ex)
        return {};
    return std::dynamic_pointer_cast<vfp::domain::IProductionFrameSink>(ex->roundCapturePort());
}

QString MvsImageSourceNode::productionCameraId() const
{
    QMutexLocker locker(&m_mutex);
    if (!m_globalCameraName.isEmpty())
        return m_globalCameraName;
    if (!m_cameraName.isEmpty())
        return m_cameraName;
    return m_cameraConsumerId;
}

bool MvsImageSourceNode::grabImage()
{
    VFP_DEBUG << "MvsImageSourceNode::grabImage - 开始真实取图";

    // AH7e：cameraChanged 是 QueuedConnection，GCM 强制拆句柄后本节点可能还缓存着旧
    // 指针；每次 SDK 调用前复核"还是不是全局相机的当前句柄"，堵住队列事件送达前的 UAF 窗口。
    QString guardCameraName;
    void *guardHandle = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        guardCameraName = m_globalCameraName;
        guardHandle = m_hCamera;
        m_lastGrabError.clear();
    }
    const auto handleCurrent = [this, &guardCameraName, guardHandle]() -> bool {
        if (guardCameraName.isEmpty())
            return true;   // 本地相机由本节点独占，不经 GCM
        return GlobalCameraManager::instance()->isHandleCurrent(guardCameraName, guardHandle);
    };

    if (!guardHandle || !handleCurrent()) {
        VFP_DEBUG << "取图失败: 相机句柄为空或已被拆除";
        return false;
    }

    // AH7i：缓冲扩容到 SDK 写入完成必须整体串行，否则并发 resize 会让 imgBuf 悬垂。
    QMutexLocker bufferLocker(&m_frameBufferMutex);
    try {
        // 使用 MVS SDK 获取一帧图像
        MV_FRAME_OUT_INFO_EX frameInfo;
        memset(&frameInfo, 0, sizeof(MV_FRAME_OUT_INFO_EX));
        unsigned int payload = 0;
        {
            QMutexLocker locker(&m_mutex);
            payload = m_payloadSize;
        }
        if (payload == 0) {
            VFP_DEBUG << "取图失败: PayloadSize 为 0，相机可能尚未正确配置";
            return false;
        }

        // 帧缓冲**复用成员**（r19 P2）：原来每帧 vector(payload) 会把 10MB 先清零再被 SDK
        // 整个覆盖（满速约 300MB/s 的无用 memset）。只在容量不足时扩容——扩容那一次清零，
        // 摊薄到"换分辨率/首次取图"，稳态零 memset。
        if (m_frameBuffer.size() < payload)
            m_frameBuffer.resize(payload);
        unsigned char *imgBuf = m_frameBuffer.data();
        unsigned int nDataSize = payload;

        // 运行模式（FlowMode）是相机触发模式的权威来源（followFlowMode=true 时）：工具栏切到
        // 硬触发/软触发/连续时，相机寄存器必须跟着切，否则自由运行相机 + 硬触发流程会把连续帧
        // 当成触发件。followFlowMode=false 的旧方案保持节点自身 triggerMode（兼容开关）。
        auto ctx = ownerContext() ? ownerContext() : FlowExecutor::currentContext();
        TriggerMode effectiveTrigger = FREE_RUN;
        bool followFlowMode = true;
        int acquisitionMode = 0;
        {
            QMutexLocker locker(&m_mutex);
            effectiveTrigger = m_triggerMode;
            followFlowMode = m_followFlowMode;
            acquisitionMode = m_acquisitionMode;
        }
        if (ctx)
            effectiveTrigger = resolveEffectiveTrigger(static_cast<int>(ctx->flowMode()),
                                                       effectiveTrigger, followFlowMode);
        {
            bool needApply = false;
            {
                QMutexLocker locker(&m_mutex);
                needApply = !m_triggerConfigApplied || m_appliedTriggerMode != effectiveTrigger;
            }
            if (needApply)
                applyTriggerConfigFor(effectiveTrigger);
        }

        // OP-041 生产 FIFO 接线：真实轮次内取图前先声明本轮应到 1 帧（同一节点同轮只声明一次），
        // 取图成功后把帧发布进采集端口队列并取回；队列满/错关联/无会话都判红本轮。
        auto productionSink = productionFrameSink();
        const QString productionCamera = productionSink ? productionCameraId() : QString();
        if (productionSink)
            productionSink->beginCameraFrame(productionCamera, m_cameraConsumerId);

        void *hCamera = nullptr;
        {
            QMutexLocker locker(&m_mutex);
            hCamera = m_hCamera;
        }

        // OP-040/EXEC-201 SDK 回调采集（acquisitionMode=1，默认开启）：
        // 本地相机由节点注册回调；全局相机由 GlobalCameraManager 统一管理句柄、回调注册与
        // 按租约 owner 分发。注册失败显式判红，不静默回退同步拉帧（避免硬触发帧滞留 SDK 缓冲）。
        bool callbackMode = false;
        if (acquisitionMode == 1) {
            if (guardCameraName.isEmpty()) {
                callbackMode = m_callbackRegistered.load(std::memory_order_acquire);
                if (!callbackMode
                    && m_callbackFailedHandle.load(std::memory_order_acquire) != hCamera)
                    callbackMode = ensureCallbackRegistered(hCamera);
            } else {
                // 每次取图都登记：关闭超时可能已注销 SDK 回调，但节点仍记着已注册。
                // registerGlobalFrameSink 对同一 owner 幂等，回调缺失时会重新绑定。
                QString globalWhy;
                if (GlobalCameraManager::instance()->registerGlobalFrameSink(
                        guardCameraName, m_cameraConsumerId, this, &globalWhy)) {
                    m_callbackRegistered.store(true, std::memory_order_release);
                    callbackMode = true;
                } else {
                    m_callbackRegistered.store(false, std::memory_order_release);
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = globalWhy.isEmpty()
                        ? QStringLiteral("全局相机 SDK 回调注册失败")
                        : globalWhy;
                    return false;
                }
            }
        } else if (guardCameraName.isEmpty()
                   && m_callbackRegistered.load(std::memory_order_acquire)) {
            // 回调模式切回同步拉帧：SDK 回调与 GetOneFrameTimeout 不能混用，先注销回调再拉帧。
            if (!ensureCallbackUnregistered(hCamera)) {
                QMutexLocker locker(&m_mutex);
                m_lastGrabError = QStringLiteral("切回同步拉帧时注销 SDK 回调失败");
                return false;
            }
        } else if (!guardCameraName.isEmpty()
                   && m_callbackRegistered.load(std::memory_order_acquire)) {
            GlobalCameraManager::instance()->unregisterGlobalFrameSink(
                guardCameraName, m_cameraConsumerId);
            m_callbackRegistered.store(false, std::memory_order_release);
        }

        int width = 0;
        int height = 0;
        unsigned int pixelType = 0;
        cv::Mat frameMat;
        QString pixelWhy;
        // WS-21：帧信息（帧号/时间戳）随图像走；0 = 未知，不伪造。
        // 触发号不在这里取：统一由执行器轮次身份（外部触发号）写进帧信息（WS-22）。
        quint64 frameNumber = 0;
        qint64 frameTimestampMs = 0;

        if (callbackMode) {
            // 回调线程已把帧复制进 m_ingressQueue；轮内按触发模式取帧。
            // 触发模式下入口队列的满拒绝/缺口/重复/无效帧都算丢帧，经采集端口上报判红；
            // 自由运行只取最新帧（旧帧被新帧覆盖不算故障）。
            const bool reportIngressDrops = (effectiveTrigger != FREE_RUN);
            ProductionFrameQueue::Stats ingressBaseline;
            quint64 invalidBaseline = 0;
            if (reportIngressDrops) {
                ingressBaseline = m_ingressQueue.stats();
                invalidBaseline = m_ingressInvalidFrames.load(std::memory_order_relaxed);
            }
            const auto reportIngressDropsNow = [&]() {
                // 自由运行不把丢帧当故障，但要把计数取走，避免带进下一次触发轮；
                // 触发轮只有接了生产端口才有上报通道，没有端口时保留计数，不静默吞掉。
                quint64 unownedDrops = 0;
                if (!guardCameraName.isEmpty() && (!reportIngressDrops || productionSink)) {
                    unownedDrops = GlobalCameraManager::instance()->takeUnownedFrameDrops(
                        guardCameraName);
                }
                if (!reportIngressDrops || !productionSink)
                    return;
                const auto now = m_ingressQueue.stats();
                const quint64 invalidNow = m_ingressInvalidFrames.load(std::memory_order_relaxed);
                quint64 dropped = invalidNow >= invalidBaseline ? invalidNow - invalidBaseline : 0;
                if (now.generation == ingressBaseline.generation) {
                    if (now.rejectedFull >= ingressBaseline.rejectedFull)
                        dropped += now.rejectedFull - ingressBaseline.rejectedFull;
                    if (now.rejectedClosed >= ingressBaseline.rejectedClosed)
                        dropped += now.rejectedClosed - ingressBaseline.rejectedClosed;
                    if (now.gaps >= ingressBaseline.gaps)
                        dropped += now.gaps - ingressBaseline.gaps;
                    if (now.duplicates >= ingressBaseline.duplicates)
                        dropped += now.duplicates - ingressBaseline.duplicates;
                }
                dropped += unownedDrops;
                if (dropped > 0)
                    productionSink->noteDroppedFrames(productionCamera, dropped);
            };
            const auto cancelled = [&ctx]() {
                // 与同步拉帧硬触发同口径：无运行上下文时不得死等。
                return !ctx || ctx->state() != ExecutionState::Running;
            };
            // 全局相机回调按租约 owner 分发：取帧期间须整段持有租约，否则
            // GlobalCameraManager::dispatchGlobalFrame 不会把帧投给本消费者。
            GlobalCameraManager *leaseManager = GlobalCameraManager::instance();
            bool leaseHeld = false;
            struct CallbackLeaseGuard {
                GlobalCameraManager *manager = nullptr;
                QString camera;
                QString owner;
                bool *held = nullptr;
                ~CallbackLeaseGuard() {
                    if (held && *held && manager)
                        manager->releaseCameraLease(camera, owner);
                }
            } leaseGuard{leaseManager, guardCameraName, m_cameraConsumerId, &leaseHeld};
            if (!guardCameraName.isEmpty()) {
                QString leaseWhy;
                if (!leaseManager->acquireCameraLease(guardCameraName, m_cameraConsumerId,
                                                      5000, &leaseWhy, cancelled)) {
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = leaseWhy;
                    return false;
                }
                leaseHeld = true;
            }
            ProductionFrame ingressFrame;
            bool gotFrame = false;
            QString waitWhy;
            if (effectiveTrigger == SOFTWARE_TRIGGER) {
                // 软触发：清 SDK 缓冲 → 丢弃入口队列残留帧 → 下发软触发，三步必须在
                // 同一把按句柄 SDK 锁内完成；否则回调线程可在 discardPending 与
                // TriggerSoftware 之间 push 触发前帧，被 waitTake 误当本轮结果交付。
                int triggerRet = MV_OK;
                {
                    QMutexLocker sdkLocker(&GlobalCameraManager::sdkMutexFor(hCamera));
                    if (!handleCurrent())
                        return false;
                    MV_CC_ClearImageBuffer(hCamera);
                    m_ingressQueue.discardPending();
                    triggerRet = MV_CC_SetCommandValue(hCamera, "TriggerSoftware");
                }
                if (triggerRet != MV_OK) {
                    VFP_DEBUG << "软触发下发失败，错误码:" << triggerRet;
                    reportIngressDropsNow();
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = QStringLiteral("软触发下发失败（错误码 %1）").arg(triggerRet);
                    return false;
                }
                gotFrame = m_ingressQueue.waitTake(&ingressFrame, 1000, cancelled);
                if (!gotFrame)
                    waitWhy = QStringLiteral("软触发后 1000 ms 内未收到 SDK 回调帧");
            } else if (effectiveTrigger == HARDWARE_TRIGGER) {
                // 硬触发：分片等待回调帧（200ms），流程停止时退出（与同步拉帧同口径）。
                while (!gotFrame) {
                    if (cancelled())
                        break;
                    gotFrame = m_ingressQueue.waitTake(&ingressFrame, 200, cancelled);
                }
                if (!gotFrame)
                    waitWhy = QStringLiteral("硬触发等待期间未收到 SDK 回调帧");
            } else {
                gotFrame = m_ingressQueue.waitLatest(&ingressFrame, 1000, cancelled);
                if (!gotFrame)
                    waitWhy = QStringLiteral("连续采集 1000 ms 内未收到 SDK 回调帧");
            }
            reportIngressDropsNow();
            if (!gotFrame) {
                VFP_DEBUG << "回调取图失败:" << waitWhy;
                QMutexLocker locker(&m_mutex);
                m_lastGrabError = waitWhy;
                return false;
            }
            m_consecutiveGrabFailures = 0;
            width = ingressFrame.width;
            height = ingressFrame.height;
            pixelType = static_cast<unsigned int>(ingressFrame.pixelType);
            frameNumber = ingressFrame.sequence;
            frameTimestampMs = ingressFrame.timestampMs;
            VFP_DEBUG << "回调取图成功: " << width << "x" << height
                      << " pixelType=0x" << QString::number(static_cast<int>(pixelType), 16);
            if (productionSink) {
                // 轮次身份由执行器上下文填写；triggerId 由采集端口盖章。
                const auto identity = ctx ? ctx->roundIdentity() : FlowRunContext::RoundIdentity{};
                ingressFrame.runId = identity.runId;
                ingressFrame.roundId = identity.roundId;
                QString publishWhy;
                if (!productionSink->publishCameraFrame(productionCamera, ingressFrame, &publishWhy)) {
                    VFP_DEBUG << "生产帧入队失败:" << publishWhy;
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = publishWhy;
                    return false;
                }
                ProductionFrame taken;
                if (!productionSink->takeCameraFrame(productionCamera, &taken)) {
                    VFP_DEBUG << "生产帧取回失败";
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = QStringLiteral("生产帧队列未交付本轮相机帧（相机 %1）")
                                          .arg(productionCamera);
                    return false;
                }
                frameNumber = taken.sequence;
                frameTimestampMs = taken.timestampMs;
                if (!wrapProductionFrame(taken, &frameMat, &pixelWhy)) {
                    VFP_DEBUG << "取图失败:" << pixelWhy;
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = pixelWhy;
                    return false;
                }
            } else if (!buildFrameMatFromPixelType(pixelType, width, height,
                                                   reinterpret_cast<const unsigned char *>(
                                                       ingressFrame.bytes.constData()),
                                                   &frameMat, &pixelWhy)) {
                VFP_DEBUG << "取图失败:" << pixelWhy;
                QMutexLocker locker(&m_mutex);
                m_lastGrabError = pixelWhy;
                return false;
            }
        } else {
            // 同步拉帧路径（默认）：同一句柄的 SDK 调用必须串行（r19 P1-4）：两个节点共用一个
            // 全局相机时，并发调 MVS SDK 是 UB。取图/软触发都进这把按句柄的锁。
            // 软触发模式下清缓冲、下发软触发与取帧必须在同一把锁内完成：两个流程共用同一全局相机时，
            // 若中间释放锁，另一流程的 ClearImageBuffer 会清掉本流程刚触发、尚未取走的帧。
            // OP-040 共享相机单 owner 仲裁：全局相机的"触发→取帧"整段由采集租约独占，
            // 另一流程必须等租约释放（超时可见失败），不能插进本流程的触发与取帧之间。
            struct CameraLeaseGuard {
                GlobalCameraManager *manager = nullptr;
                QString camera;
                QString owner;
                bool held = false;
                ~CameraLeaseGuard() { release(); }
                void release()
                {
                    if (held && manager)
                        manager->releaseCameraLease(camera, owner);
                    held = false;
                }
            } lease;
            lease.manager = GlobalCameraManager::instance();
            lease.camera = guardCameraName;
            lease.owner = m_cameraConsumerId;
            const auto leaseCancelled = [&ctx]() {
                return ctx && ctx->state() != ExecutionState::Running;
            };
            constexpr int kLeaseWaitMs = 5000;
            constexpr int kHardwarePollMs = 200;
            const bool hardwareWait = (effectiveTrigger == HARDWARE_TRIGGER);

            // 未取到帧前不得当作成功（WS-18：旧写法 nRet 初值为 MV_OK，等待循环一次也不执行）。
            int nRet = static_cast<int>(MV_E_NODATA);
            if (hardwareWait) {
                // 硬触发：整段持有采集租约直到取到帧/流程停止，杜绝等待间隙另一流程插入
                // ClearImageBuffer 或抢帧；代价是共享同一全局相机的另一流程可能等 5s 超时
                // 判红（显式失败，不静默错帧）。单次 SDK 等待 200ms 保证停止响应 ~200ms。
                if (!lease.camera.isEmpty()) {
                    QString leaseWhy;
                    if (!lease.manager->acquireCameraLease(lease.camera, lease.owner,
                                                           kLeaseWaitMs, &leaseWhy,
                                                           leaseCancelled)) {
                        VFP_DEBUG << "硬触发采集租约获取失败:" << leaseWhy;
                        QMutexLocker locker(&m_mutex);
                        m_lastGrabError = leaseWhy;
                        return false;
                    }
                    lease.held = true;
                }
                // 等待循环见 waitHardwareFrame：超时继续等，流程停止即退出，非超时错误交给下方重连。
                const HardwareWaitOutcome outcome = waitHardwareFrame(
                    [&]() -> std::optional<int> {
                        QMutexLocker sdkLocker(&GlobalCameraManager::sdkMutexFor(hCamera));
                        if (!handleCurrent())
                            return std::nullopt;
                        return MV_CC_GetOneFrameTimeout(hCamera, imgBuf, nDataSize,
                                                        &frameInfo, kHardwarePollMs);
                    },
                    [&ctx]() { return !ctx || ctx->state() != ExecutionState::Running; },
                    MV_OK, static_cast<int>(MV_E_NODATA), &nRet);
                lease.release();
                if (outcome == HardwareWaitOutcome::HandleLost)
                    return false;
                if (outcome == HardwareWaitOutcome::Cancelled) {
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = QStringLiteral("硬触发等待期间流程已停止，未取到帧");
                    return false;
                }
            } else {
                if (!lease.camera.isEmpty()) {
                    QString leaseWhy;
                    if (!lease.manager->acquireCameraLease(lease.camera, lease.owner, kLeaseWaitMs,
                                                           &leaseWhy, leaseCancelled)) {
                        VFP_DEBUG << "采集租约获取失败:" << leaseWhy;
                        QMutexLocker locker(&m_mutex);
                        m_lastGrabError = leaseWhy;
                        return false;
                    }
                    lease.held = true;
                }
                if (effectiveTrigger == SOFTWARE_TRIGGER) {
                    QMutexLocker sdkLocker(&GlobalCameraManager::sdkMutexFor(hCamera));
                    if (!handleCurrent())
                        return false;
                    MV_CC_ClearImageBuffer(hCamera);
                    MV_CC_SetCommandValue(hCamera, "TriggerSoftware");
                    nRet = MV_CC_GetOneFrameTimeout(hCamera, imgBuf, nDataSize, &frameInfo, 1000);
                } else {
                    QMutexLocker sdkLocker(&GlobalCameraManager::sdkMutexFor(hCamera));   // r19 P1-4
                    if (!handleCurrent())
                        return false;
                    nRet = MV_CC_GetOneFrameTimeout(hCamera, imgBuf, nDataSize, &frameInfo, 1000);
                }
                lease.release();
            }
            if (nRet != MV_OK) {
                VFP_DEBUG << "取图失败，错误码:" << nRet;
                {
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = QStringLiteral("取图失败（SDK 错误码 0x%1）")
                                          .arg(QString::number(static_cast<quint32>(nRet), 16).toUpper());
                }

                // 取图失败自动重连（连续/软触发模式下相机断开后自动恢复）
                lease.release();
                if (tryAutoReconnect()) {
                    return grabImage();
                }
                return false;
            }

            // 取图成功：重置失败计数
            m_consecutiveGrabFailures = 0;

            width = static_cast<int>(frameInfo.nWidth);
            height = static_cast<int>(frameInfo.nHeight);
            pixelType = frameInfo.enPixelType;
            unsigned char* imgPtr = imgBuf;
            frameNumber = frameInfo.nFrameNum;
            frameTimestampMs = frameInfo.nHostTimeStamp > 0
                ? static_cast<qint64>(frameInfo.nHostTimeStamp)
                : QDateTime::currentMSecsSinceEpoch();

            VFP_DEBUG << "取图成功: " << width << "x" << height
                      << " pixelType=0x" << QString::number(static_cast<int>(pixelType), 16);

            // ADR-20261223：直接构造 ImageFrame/cv::Mat，不再经过 HALCON。
            // 相机缓冲会被复用，必须 clone 一份交给下游。
            // 未知像素格式显式失败（不再按 Mono8 后备解释）：Bayer/打包格式按 Mono8 读会静默错图。
            if (productionSink) {
                // OP-041：帧先进入生产 FIFO（自有字节副本），再按 FIFO 交付的帧构造图像；
                // 入队被拒（满/关闭/错关联）或取帧失败都不得静默放过。
                const auto identity = ctx ? ctx->roundIdentity() : FlowRunContext::RoundIdentity{};
                ProductionFrame frame;
                QString frameWhy;
                const qint64 hostTimestamp = frameInfo.nHostTimeStamp > 0
                    ? static_cast<qint64>(frameInfo.nHostTimeStamp)
                    : QDateTime::currentMSecsSinceEpoch();
                if (!buildProductionFramePooled(frameInfo.enPixelType, width, height, imgPtr,
                                                frameInfo.nFrameNum, hostTimestamp,
                                                frameInfo.nFrameLen, &frame, &frameWhy)) {
                    VFP_DEBUG << "取图失败:" << frameWhy;
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = frameWhy;
                    return false;
                }
                frame.runId = identity.runId;
                frame.roundId = identity.roundId;
                QString publishWhy;
                if (!productionSink->publishCameraFrame(productionCamera, frame, &publishWhy)) {
                    VFP_DEBUG << "生产帧入队失败:" << publishWhy;
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = publishWhy;
                    return false;
                }
                ProductionFrame taken;
                if (!productionSink->takeCameraFrame(productionCamera, &taken)) {
                    VFP_DEBUG << "生产帧取回失败";
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = QStringLiteral("生产帧队列未交付本轮相机帧（相机 %1）")
                                          .arg(productionCamera);
                    return false;
                }
                frameNumber = taken.sequence;
                frameTimestampMs = taken.timestampMs;
                if (!wrapProductionFrame(taken, &frameMat, &pixelWhy)) {
                    VFP_DEBUG << "取图失败:" << pixelWhy;
                    QMutexLocker locker(&m_mutex);
                    m_lastGrabError = pixelWhy;
                    return false;
                }
            } else if (!buildFrameMatFromPixelType(pixelType, width, height, imgPtr,
                                                   &frameMat, &pixelWhy)) {
                VFP_DEBUG << "取图失败:" << pixelWhy;
                QMutexLocker locker(&m_mutex);
                m_lastGrabError = pixelWhy;
                return false;
            }
        }
        if (frameMat.empty()) {
            VFP_DEBUG << "取图失败：像素缓冲构造为空";
            return false;
        }
        ImageFrame image(frameMat);
        {
            // WS-21：帧信息跟着图像走（帧号/相机时间戳/相机号/触发号/有效位深），发布前写好。
            // WS-22：触发号取执行器轮次身份里的外部触发号（GTM 单调序号）；无外部触发为 0，
            // 不拿采集端口的轮级关联令牌冒充触发号。
            const auto identity = ctx ? ctx->roundIdentity() : FlowRunContext::RoundIdentity{};
            FrameInfo info;
            info.frameNumber = frameNumber;
            info.timestampMs = frameTimestampMs;
            info.cameraId = productionCameraId();
            info.triggerId = identity.triggerId;
            info.validBits = validBitsForPixelType(pixelType);
            image.setFrameInfo(info);
        }

        // 更新成员 & 输出端口
        {
            QMutexLocker locker(&m_mutex);
            m_outputImage = image;
            m_outputImageWidth  = width;
            m_outputImageHeight = height;

            QString pfName = GlobalCameraManager::pixelFormatEnumToName(pixelType);
            m_outputPixelFormat = pfName.isEmpty() ? QStringLiteral("Mono8") : pfName;
            // 相机帧没有本地文件名，切源后不得继续显示上一张本地图的 imageName。
            m_imageName.clear();
        }

        QSharedPointer<DataObject> output(new DataObject(DataObject::DataType::Image, QVariant()));
        output->setImage(image);
        setOutputData(0, output);

        VFP_DEBUG << "真实取图成功:" << width << "x" << height
                  << " fmt=" << m_outputPixelFormat;
        return true;

    } catch (const std::exception& e) {
        VFP_DEBUG << "取图异常:" << e.what();
        return false;
    } catch (...) {
        VFP_DEBUG << "取图未知异常";
        return false;
    }
}

bool MvsImageSourceNode::loadImageFromFile()
{
    // P10 补齐：结果与状态回读、索引保护、mono8、自动切换——对齐 ImageReadNode 以替代之
    QMutexLocker locker(&m_mutex);
    const auto fail = [this](const QString &why) {
        VFP_DEBUG << "MVS 本地读图失败:" << why;
        return failLocked(why);
    };

    if (m_imageFiles.isEmpty())
        return fail(QStringLiteral("没有可读取的本地图像（请选图片或文件夹）"));
    if (m_currentImageIndex < 0 || m_currentImageIndex >= m_imageFiles.size())
        return fail(QStringLiteral("当前图像索引越界"));

    const QString filePath = m_imageFiles[m_currentImageIndex];
    m_displayImageIndex = m_currentImageIndex;
    try {
        // 文件→ImageFrame（OpenCV 解码，含 mono8 转换）下沉纯读取层；清单/索引/状态仍在本节点。
        const auto loaded = vfp::operators::readLocalImage(filePath, m_mono8Mode);
        if (!loaded.ok)
            return fail(loaded.error);
        m_outputImage = loaded.image;
        {
            // WS-21：本地图源帧信息——帧号=文件序号（1 起），时间戳=文件修改时间，相机号=file。
            // WS-22：触发号取执行器轮次身份里的外部触发号（外部触发轮才有，无则 0）。
            const auto ctx = ownerContext() ? ownerContext() : FlowExecutor::currentContext();
            const auto identity = ctx ? ctx->roundIdentity() : FlowRunContext::RoundIdentity{};
            FrameInfo info;
            info.frameNumber = quint64(m_currentImageIndex + 1);
            info.timestampMs = QFileInfo(filePath).lastModified().toMSecsSinceEpoch();
            info.cameraId = QStringLiteral("file");
            info.triggerId = identity.triggerId;
            info.validBits = loaded.image.depth() == CV_16U ? 16 : 8;
            m_outputImage.setFrameInfo(info);
        }
        m_outputImageWidth = m_outputImage.Width();
        m_outputImageHeight = m_outputImage.Height();
        const int channels = m_outputImage.CountChannels();
        m_outputPixelFormat = (m_mono8Mode || channels == 1)
                                  ? QStringLiteral("mono8")
                                  : (channels == 3 ? QStringLiteral("RGB8") : QStringLiteral("unknown"));
        m_imageName = QFileInfo(filePath).fileName();
        m_imageWidth = m_outputImageWidth;
        m_imageHeight = m_outputImageHeight;

        QSharedPointer<DataObject> output(new DataObject(DataObject::DataType::Image, QVariant()));
        output->setImage(m_outputImage);
        setOutputData(0, output);

        markSuccessLocked();

        // 自动切换：本轮换下一张，取模循环（与 ImageReadNode 同口径）
        if (m_autoSwitch && m_allowAutoAdvance && !m_imageFiles.isEmpty())
            m_currentImageIndex = (m_currentImageIndex + 1) % m_imageFiles.size();
        // P10 修复：m_allowAutoAdvance 是一次性"本轮不前进"标志（本地图区指定某张时置 false）。
        // 读完即恢复允许，否则流程后续轮会永远停在同一张；run(bool) 每轮仍可显式改写它。
        m_allowAutoAdvance = true;
        emit thumbnailUpdated();
        return true;
    } catch (const std::exception &e) {
        return fail(QStringLiteral("图像读取异常：") + QString::fromUtf8(e.what()));
    } catch (...) {
        return fail(VmSharedText::imageReadUnknownError());
    }
}

void MvsImageSourceNode::updateImageFiles()
{
    // AH6k：路径无效/空目录要即时可见，不能等执行到 loadImageFromFile 才报错。
    // 选完当下 moduleStatus=false + lastError 说清原因，操作员不必跑一轮才知道选错。
    const auto reportPathProblem = [this](const QString &why) {
        m_executionSuccess = false;
        m_params[QStringLiteral("moduleStatus")] = false;
        m_params[QStringLiteral("lastError")] = why;
        VFP_DEBUG << "MVS 本地路径不可用:" << why;
    };

    if (!m_isDirectory || m_filePath.isEmpty())
        return;
    /// 179 行：相对目录形态执行锚定方案目录（目录内拾取本就换相对形态存参）
    const QString resolved = ProjectPaths::resolveExecutionPath(m_filePath);
    const QFileInfo info(resolved);
    if (info.isFile()) {
        // P10 补齐：单文件形态（原实现把单文件也当目录，entryList 得空表）
        m_imageFiles = QStringList{resolved};
    } else if (info.isDir()) {
        QDir dir(resolved);
        // P10 补齐：补 *.jpeg（与 ImageReadNode 的过滤口径一致）
        m_imageFiles = dir.entryList({"*.bmp", "*.jpg", "*.jpeg", "*.png", "*.tif", "*.tiff"},
                                     QDir::Files, QDir::Name);
        for (int i = 0; i < m_imageFiles.size(); i++)
            m_imageFiles[i] = dir.absoluteFilePath(m_imageFiles[i]);
        if (m_imageFiles.isEmpty())
            reportPathProblem(QStringLiteral("所选文件夹内没有可读取的图像：") + m_filePath);
    } else {
        m_imageFiles.clear();
        reportPathProblem(QStringLiteral("本地图像路径不存在或不是图片/文件夹：") + m_filePath);
    }
    if (!m_imageFiles.isEmpty()) {
        m_currentImageIndex = qBound(0, m_currentImageIndex, m_imageFiles.size() - 1);
        m_params.remove(QStringLiteral("lastError"));
    }
}

void MvsImageSourceNode::readCameraParams()
{
    QMutexLocker locker(&m_mutex);
    VFP_DEBUG << "MvsImageSourceNode::readCameraParams";

    if (!m_hCamera) {
        VFP_DEBUG << "相机句柄为空，无法读取参数";
        return;
    }
    QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(m_hCamera));
    try {
        // 使用真实 MVS SDK 读取参数
        {
            // 曝光
            MVCC_FLOATVALUE stFloat;
            memset(&stFloat, 0, sizeof(MVCC_FLOATVALUE));
            if (MV_CC_GetFloatValue(m_hCamera, "ExposureTime", &stFloat) == MV_OK) {
                m_exposureTime = stFloat.fCurValue;
            }
            // 增益
            memset(&stFloat, 0, sizeof(MVCC_FLOATVALUE));
            if (MV_CC_GetFloatValue(m_hCamera, "Gain", &stFloat) == MV_OK) {
                m_gain = stFloat.fCurValue;
            }
            // 帧率
            memset(&stFloat, 0, sizeof(MVCC_FLOATVALUE));
            if (MV_CC_GetFloatValue(m_hCamera, "AcquisitionFrameRate", &stFloat) == MV_OK) {
                m_frameRate = stFloat.fCurValue;
            }
            // 像素格式 — 使用整数枚举值读取
            {
                unsigned int hwVal = GlobalCameraManager::readPixelFormatValue(m_hCamera);
                QString hwPixelFormat = GlobalCameraManager::pixelFormatEnumToName(hwVal);
                if (!hwPixelFormat.isEmpty()) {
                    m_pixelFormat = hwPixelFormat;
                    m_outputPixelFormat = hwPixelFormat;
                    VFP_DEBUG << "读取像素格式:" << hwPixelFormat;
                } else {
                    VFP_DEBUG << "读取像素格式失败，枚举值:" << hwVal;
                }
            }
            VFP_DEBUG << "相机参数读取完成";
            VFP_DEBUG << "曝光:" << m_exposureTime << "增益:" << m_gain
                      << "帧率:" << m_frameRate << "像素格式:" << m_pixelFormat;
        }
    } catch (...) {
        VFP_DEBUG << "读取相机参数失败";
    }
}

bool MvsImageSourceNode::openCamera()
{
    QMutexLocker locker(&m_mutex);

    // 本地相机排空超时后 m_hCamera 仍持有旧句柄（m_cameraOpened 保持 true）：
    // 下一轮 process() 不得再排队 OpenCamera 重复 CreateHandle。
    if (m_globalCameraName.isEmpty() && m_hCamera && m_cameraOpened)
        return true;

    // 如果设置了全局相机，直接使用全局相机的句柄
    if (!m_globalCameraName.isEmpty()) {
        GlobalCameraManager *manager = GlobalCameraManager::instance();
        void* cameraHandle = manager->getCameraHandle(m_globalCameraName);
        if (cameraHandle) {
            m_hCamera = cameraHandle;
            // 采用句柄也要查 PayloadSize（r19 P1-4）：默认 10MB 缓冲装不下高分辨率帧
            //（2448x2048 RGB8 约 15MB），现场表现为每帧取图失败 + 重连风暴。
            {
                MVCC_INTVALUE stIntParam;
                memset(&stIntParam, 0, sizeof(MVCC_INTVALUE));
                if (MV_CC_GetIntValue(cameraHandle, "PayloadSize", &stIntParam) == MV_OK
                    && stIntParam.nCurValue > 0) {
                    m_payloadSize = static_cast<unsigned int>(stIntParam.nCurValue);
                    VFP_DEBUG << "采用句柄的 PayloadSize:" << m_payloadSize;
                }
            }
            m_cameraOpened = true;
            VFP_DEBUG << "直接使用全局相机句柄，相机已打开";
            emit cameraStatusChanged(true);
            return true;
        }
    }
    
    // 否则启动后台线程执行相机打开操作
    QThreadPool::globalInstance()->start(new CameraOperationTask(this, CameraOperationTask::OpenCamera));
    return true;
}

void MvsImageSourceNode::openCameraInThread()
{
    // 注意（2026-10-25 复核 P3-3）：m_closing 的语义是"关闭进行中"，由 closeCamera 成对
    // 置/清，打开动作**不碰**它——否则"关闭排空期间"一个 OpenCamera 任务会把闸清回 false，
    // 新到的 Apply 任务又踩着拆句柄窗口。打开失败/成功都不影响闸。
    try {
        QString cameraName;
        {
            QMutexLocker locker(&m_mutex);
            cameraName = m_cameraName;
        }

        VFP_DEBUG << "正在打开本地相机:" << cameraName;

        // 使用真实 MVS SDK 枚举设备查找
        MV_CC_DEVICE_INFO_LIST stDeviceList;
        memset(&stDeviceList, 0, sizeof(MV_CC_DEVICE_INFO_LIST));
        int nRet = MV_CC_EnumDevices(MV_GIGE_DEVICE | MV_USB_DEVICE, &stDeviceList);
        if (nRet != MV_OK) {
            VFP_DEBUG << "枚举设备失败，错误码:" << nRet;
            emit cameraStatusChanged(false);
            return;
        }

        MV_CC_DEVICE_INFO* pTargetDevice = nullptr;
        // 在设备名中定位序号
        // "Camera N" -> N-1 索引
        int idx = cameraName.indexOf("Camera ");
        if (idx >= 0) {
            QString numStr = cameraName.mid(idx + 7);
            int spacePos = numStr.indexOf(' ');
            if (spacePos > 0) numStr = numStr.left(spacePos);
            bool ok = false;
            int n = numStr.toInt(&ok);
            if (ok && n >= 1 && static_cast<unsigned int>(n) <= stDeviceList.nDeviceNum) {
                pTargetDevice = stDeviceList.pDeviceInfo[n - 1];
            }
        }

        if (!pTargetDevice) {
            VFP_DEBUG << "未找到匹配的设备:" << cameraName;
            emit cameraStatusChanged(false);
            return;
        }

        void* hCamera = nullptr;
        nRet = MV_CC_CreateHandle(&hCamera, pTargetDevice);
        if (nRet != MV_OK) {
            VFP_DEBUG << "创建相机句柄失败，错误码:" << nRet;
            emit cameraStatusChanged(false);
            return;
        }

        // 打开设备
        nRet = MV_CC_OpenDevice(hCamera);
        if (nRet != MV_OK) {
            VFP_DEBUG << "打开设备失败，错误码:" << nRet;
            MV_CC_DestroyHandle(hCamera);
            emit cameraStatusChanged(false);
            return;
        }

        // OP-040：回调采集模式在 StartGrabbing 前注册 SDK 图像回调（SDK 推荐顺序：
        // 先注册回调再开始采集；回调模式与 GetOneFrameTimeout 不能混用）。
        bool wantCallback = false;
        {
            QMutexLocker locker(&m_mutex);
            wantCallback = (m_acquisitionMode == 1);
        }
        bool callbackRegistered = false;
        if (wantCallback) {
            m_ingressQueue.open();
            m_ingressQueue.clear();
            m_ingressInvalidFrames.store(0, std::memory_order_relaxed);
            nRet = MV_CC_RegisterImageCallBackEx(hCamera, &MvsImageSourceNode::sdkFrameCallback, this);
            if (nRet == MV_OK) {
                callbackRegistered = true;
            } else {
                VFP_DEBUG << "注册 SDK 图像回调失败，回退同步拉帧，错误码:" << nRet;
            }
        }

        // 开始采集
        nRet = MV_CC_StartGrabbing(hCamera);
        if (nRet != MV_OK) {
            // 失败就别报"已打开"（r19 P2 同族）：后续每帧取图必失败，还会触发重连风暴
            VFP_DEBUG << "开始采集失败，错误码:" << nRet;
            if (callbackRegistered)
                MV_CC_RegisterImageCallBackEx(hCamera, nullptr, nullptr);
            MV_CC_CloseDevice(hCamera);
            MV_CC_DestroyHandle(hCamera);
            emit cameraStatusChanged(false);
            return;
        }

        // 查询单帧数据量，动态分配取图缓冲（高分辨率相机 >10MB 时原固定缓冲会取图失败）
        {
            MVCC_INTVALUE stIntParam;
            memset(&stIntParam, 0, sizeof(MVCC_INTVALUE));
            if (MV_CC_GetIntValue(hCamera, "PayloadSize", &stIntParam) == MV_OK
                && stIntParam.nCurValue > 0) {
                QMutexLocker locker(&m_mutex);
                m_payloadSize = static_cast<unsigned int>(stIntParam.nCurValue);
                VFP_DEBUG << "相机 PayloadSize:" << m_payloadSize;
            }
        }

        // 按触发模式配置相机寄存器（TriggerMode/TriggerSource）
        {
            QMutexLocker locker(&m_mutex);
            m_hCamera = hCamera;
            m_cameraOpened = true;
            m_callbackRegistered.store(callbackRegistered, std::memory_order_release);
            m_callbackFailedHandle.store(
                (wantCallback && !callbackRegistered) ? hCamera : nullptr,
                std::memory_order_release);
        }
        applyTriggerConfig();

        VFP_DEBUG << "本地相机打开成功:" << cameraName;
        emit cameraStatusChanged(true);
    } catch (const std::exception& e) {
        VFP_DEBUG << "打开相机时发生异常:" << e.what();
        emit cameraStatusChanged(false);
    } catch (...) {
        VFP_DEBUG << "打开相机时发生未知异常";
        emit cameraStatusChanged(false);
    }
}

void MvsImageSourceNode::closeCamera()
{
    // P2-3（2026-10-25 复核 + 同日残留修复）：先关闸、再等相机线程池任务排空，最后拆句柄。
    // 三个要点：① 先置 closing——此后才启动/排队的任务在 run() 入口就退让，不会拿到句柄；
    //          ② 必须**在取 m_mutex 之前**等——任务开头也要取同一把锁，持锁等待会死锁；
    //          ③ 超时未排空就跳过关闭（句柄留给进程退出时回收），并撤闸让相机继续可用。
    m_closing.store(true, std::memory_order_relaxed);
    if (!CameraTaskLedger::waitDrained(CameraTaskLedger::drainTimeoutMs())) {
        VFP_DEBUG << "相机线程池任务未排空，跳过本次关闭（句柄留给进程退出时回收）";
        m_closing.store(false, std::memory_order_relaxed);   // 没关成：相机仍可用，撤闸
        return;
    }

    QMutexLocker locker(&m_mutex);
    bool closedCleanly = true;

    if (m_hCamera && m_globalCameraName.isEmpty()) {
        // 仅关闭本地相机（非全局相机）
        QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(m_hCamera));
        // OP-040 关闭排空顺序：注销回调 → 停采集 → 等在飞回调归零 → 关闭入口队列 → 拆句柄。
        if (m_callbackRegistered.exchange(false, std::memory_order_acq_rel))
            MV_CC_RegisterImageCallBackEx(m_hCamera, nullptr, nullptr);
        MV_CC_StopGrabbing(m_hCamera);
        for (int waited = 0;
             m_callbacksInFlight.load(std::memory_order_acquire) > 0 && waited < 2000;
             waited += 10) {
            QThread::msleep(10);
        }
        m_ingressQueue.close();
        m_callbackFailedHandle.store(nullptr, std::memory_order_release);
        // 在飞回调未归零时绝不能拆句柄：否则回调线程可能继续访问已销毁的 SDK 资源。
        // 半关闭比不关闭更危险：已 StopGrabbing 且关了入口队列但界面收到"已关闭"，
        // 因此须恢复同步拉帧与入口队列、保持 m_cameraOpened=true 且不发 cameraStatusChanged(false)。
        if (m_callbacksInFlight.load(std::memory_order_acquire) > 0) {
            VFP_DEBUG << "SDK 回调未在 2000 ms 内排空，跳过拆句柄并恢复同步拉帧（句柄留给进程退出时回收）";
            MV_CC_StartGrabbing(m_hCamera);
            m_ingressQueue.open();
            m_cameraOpened = true;
            closedCleanly = false;
        } else {
            MV_CC_CloseDevice(m_hCamera);
            MV_CC_DestroyHandle(m_hCamera);
            m_hCamera = nullptr;
            m_cameraOpened = false;
            VFP_DEBUG << "本地相机关闭成功";
        }
    } else if (!m_globalCameraName.isEmpty()) {
        // 全局相机由 GlobalCameraManager 管理：注销本消费者的回调登记，仅清除本地引用。
        if (m_callbackRegistered.exchange(false, std::memory_order_acq_rel))
            GlobalCameraManager::instance()->unregisterGlobalFrameSink(
                m_globalCameraName, m_cameraConsumerId);
        m_hCamera = nullptr;
        m_cameraOpened = false;
        VFP_DEBUG << "清除全局相机引用:" << m_globalCameraName;
    }
    
    // 关闭完成（成功拆句柄）→ 撤闸（P3-3）：m_closing 的语义是"关闭进行中"，
    // 由 closeCamera 成对置/清；打开动作不碰它。这样"关闭后再打开"在结构上可达。
    m_closing.store(false, std::memory_order_relaxed);
    if (closedCleanly)
        emit cameraStatusChanged(false);
}

MvsImageSourceNode::TriggerMode MvsImageSourceNode::triggerModeForFlowMode(int flowMode)
{
    switch (static_cast<FlowMode>(flowMode)) {
    case FlowMode::SoftwareTrigger:
        return SOFTWARE_TRIGGER;
    case FlowMode::HardwareTrigger:
        return HARDWARE_TRIGGER;
    case FlowMode::Continuous:
    default:
        return FREE_RUN;
    }
}

MvsImageSourceNode::TriggerMode MvsImageSourceNode::resolveEffectiveTrigger(int flowMode,
                                                                           TriggerMode nodeMode,
                                                                           bool followFlowMode)
{
    return followFlowMode ? triggerModeForFlowMode(flowMode) : nodeMode;
}

void MvsImageSourceNode::syncTriggerModeFromFlowMode(int flowMode)
{
    const TriggerMode mode = triggerModeForFlowMode(flowMode);
    {
        QMutexLocker locker(&m_mutex);
        if (!m_followFlowMode)
            return;   // 兼容开关关闭：节点自身 triggerMode 为权威，不被工具栏 FlowMode 覆盖
        if (m_triggerMode == mode)
            return;
        m_triggerMode = mode;
    }
    applyTriggerConfig();
}

void __stdcall MvsImageSourceNode::sdkFrameCallback(unsigned char *pData,
                                                    MV_FRAME_OUT_INFO_EX *pFrameInfo,
                                                    void *pUser)
{
    if (!pUser || !pData || !pFrameInfo)
        return;
    static_cast<MvsImageSourceNode *>(pUser)->onSdkFrame(pData, pFrameInfo);
}

void MvsImageSourceNode::onSdkFrame(const unsigned char *pData,
                                    const MV_FRAME_OUT_INFO_EX *pFrameInfo)
{
    if (!pData || !pFrameInfo)
        return;
    m_callbacksInFlight.fetch_add(1, std::memory_order_acq_rel);
    ingestFrameData(pData, pFrameInfo->enPixelType,
                    static_cast<int>(pFrameInfo->nWidth), static_cast<int>(pFrameInfo->nHeight),
                    pFrameInfo->nFrameNum,
                    pFrameInfo->nHostTimeStamp > 0
                        ? static_cast<qint64>(pFrameInfo->nHostTimeStamp)
                        : QDateTime::currentMSecsSinceEpoch(),
                    pFrameInfo->nFrameLen);
    m_callbacksInFlight.fetch_sub(1, std::memory_order_acq_rel);
}

void MvsImageSourceNode::onGlobalFrame(const QString &cameraName, const GlobalCameraFrame &frame)
{
    Q_UNUSED(cameraName);
    if (!frame.data)
        return;
    m_callbacksInFlight.fetch_add(1, std::memory_order_acq_rel);
    ingestFrameData(frame.data, frame.pixelType,
                    static_cast<int>(frame.width), static_cast<int>(frame.height),
                    frame.frameNum, frame.hostTimestampMs, frame.frameLen);
    m_callbacksInFlight.fetch_sub(1, std::memory_order_acq_rel);
}

void MvsImageSourceNode::ingestFrameData(const unsigned char *pData, unsigned int pixelType,
                                         int width, int height, quint64 frameNumber,
                                         qint64 hostTimestampMs, unsigned int frameLen)
{
    // 回调线程只做"映射成自有字节副本 + 入队"：不碰 GUI、执行器或 m_mutex。
    ProductionFrame frame;
    QString why;
    if (!buildProductionFramePooled(pixelType, width, height, pData,
                                    frameNumber, hostTimestampMs, frameLen,
                                    &frame, &why)) {
        m_ingressInvalidFrames.fetch_add(1, std::memory_order_relaxed);
        VFP_DEBUG << "SDK 回调帧无效:" << why;
    } else {
        m_ingressQueue.push(frame);
    }
}

ProductionFrameQueue::Stats MvsImageSourceNode::ingressQueueStats() const
{
    return m_ingressQueue.stats();
}

bool MvsImageSourceNode::ensureCallbackRegistered(void *hCamera)
{
    if (!hCamera)
        return false;
    if (m_callbackRegistered.load(std::memory_order_acquire))
        return true;
    QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(hCamera));
    if (m_callbackRegistered.load(std::memory_order_acquire))
        return true;
    // 已打开的相机切到回调模式：SDK 要求回调在 StartGrabbing 前注册，先停流、等在飞回调
    // 归零，再清入口队列并注册；在飞回调未归零时绝不能注册新回调（避免旧回调与同步拉帧
    // 混用），直接重启采集回退同步拉帧并记下该句柄不反复重试。
    MV_CC_StopGrabbing(hCamera);
    for (int waited = 0;
         m_callbacksInFlight.load(std::memory_order_acquire) > 0 && waited < 500;
         waited += 5) {
        QThread::msleep(5);
    }
    if (m_callbacksInFlight.load(std::memory_order_acquire) > 0) {
        MV_CC_StartGrabbing(hCamera);
        m_callbackFailedHandle.store(hCamera, std::memory_order_release);
        VFP_DEBUG << "切到回调模式时 SDK 在飞回调 500 ms 内未归零，已回退同步拉帧";
        return false;
    }
    m_ingressQueue.open();
    m_ingressQueue.clear();
    m_ingressInvalidFrames.store(0, std::memory_order_relaxed);
    int nRet = MV_CC_RegisterImageCallBackEx(hCamera, &MvsImageSourceNode::sdkFrameCallback, this);
    if (nRet != MV_OK) {
        MV_CC_StartGrabbing(hCamera);
        m_callbackFailedHandle.store(hCamera, std::memory_order_release);
        VFP_DEBUG << "注册 SDK 图像回调失败，回退同步拉帧，错误码:" << nRet;
        return false;
    }
    nRet = MV_CC_StartGrabbing(hCamera);
    if (nRet != MV_OK) {
        MV_CC_RegisterImageCallBackEx(hCamera, nullptr, nullptr);
        m_callbackFailedHandle.store(hCamera, std::memory_order_release);
        VFP_DEBUG << "回调注册后重启采集失败，回退同步拉帧，错误码:" << nRet;
        return false;
    }
    m_callbackRegistered.store(true, std::memory_order_release);
    return true;
}

bool MvsImageSourceNode::ensureCallbackUnregistered(void *hCamera)
{
    if (!hCamera || !m_callbackRegistered.load(std::memory_order_acquire))
        return true;
    QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(hCamera));
    if (!m_callbackRegistered.load(std::memory_order_acquire))
        return true;
    // 回调模式与 GetOneFrameTimeout 不能混用：先停流、等在飞回调归零，再注销回调并重启采集。
    // 在飞回调未归零时保留回调注册状态（m_callbackRegistered 不置 false），本轮显式失败
    // 让下一轮重试切换；绝不在回调仍在访问 this 时注销并切到同步拉帧。
    MV_CC_StopGrabbing(hCamera);
    for (int waited = 0;
         m_callbacksInFlight.load(std::memory_order_acquire) > 0 && waited < 500;
         waited += 5) {
        QThread::msleep(5);
    }
    if (m_callbacksInFlight.load(std::memory_order_acquire) > 0) {
        VFP_DEBUG << "切回同步拉帧时 SDK 在飞回调 500 ms 内未归零，暂不注销回调";
        return false;
    }
    if (!m_callbackRegistered.exchange(false, std::memory_order_acq_rel))
        return true;
    MV_CC_RegisterImageCallBackEx(hCamera, nullptr, nullptr);
    m_ingressQueue.close();
    const int nRet = MV_CC_StartGrabbing(hCamera);
    if (nRet != MV_OK) {
        VFP_DEBUG << "注销回调后重启采集失败，错误码:" << nRet;
        return false;
    }
    return true;
}

void MvsImageSourceNode::applyTriggerConfig()
{
    TriggerMode mode = FREE_RUN;
    {
        QMutexLocker locker(&m_mutex);
        mode = m_triggerMode;
    }
    applyTriggerConfigFor(mode);
}

void MvsImageSourceNode::applyTriggerConfigFor(TriggerMode mode)
{
    void *hCamera = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        hCamera = m_hCamera;
    }
    if (!hCamera) return;
    QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(hCamera));
    switch (mode) {
    case HARDWARE_TRIGGER:
        // 硬件触发：外部信号（默认 Line0）驱动帧
        MV_CC_SetEnumValue(hCamera, "TriggerMode", MV_TRIGGER_MODE_ON);
        MV_CC_SetEnumValue(hCamera, "TriggerSource", MV_TRIGGER_SOURCE_LINE0);
        // 连续→触发切换后清掉历史帧：否则 GetOneFrameTimeout 会把旧帧当成本轮工件图。
        MV_CC_ClearImageBuffer(hCamera);
        VFP_DEBUG << "相机已配置为硬触发 (Line0)";
        break;
    case SOFTWARE_TRIGGER:
        // 软触发：流程执行时下发软件触发命令（见 grabImage）
        MV_CC_SetEnumValue(hCamera, "TriggerMode", MV_TRIGGER_MODE_ON);
        MV_CC_SetEnumValue(hCamera, "TriggerSource", MV_TRIGGER_SOURCE_SOFTWARE);
        MV_CC_ClearImageBuffer(hCamera);
        VFP_DEBUG << "相机已配置为软触发";
        break;
    case FREE_RUN:
    default:
        // 自由运行：连续出帧
        MV_CC_SetEnumValue(hCamera, "TriggerMode", MV_TRIGGER_MODE_OFF);
        VFP_DEBUG << "相机已配置为自由运行";
        break;
    }
    {
        QMutexLocker locker(&m_mutex);
        m_appliedTriggerMode = mode;
        m_triggerConfigApplied = true;
    }
}

void MvsImageSourceNode::applyCameraParams()
{
    QThreadPool::globalInstance()->start(new CameraOperationTask(this, CameraOperationTask::ApplyParams));
}

void MvsImageSourceNode::applyCameraParamsInThread()
{
    VFP_DEBUG << "applyCameraParamsInThread - 开始";

    void* hCamera = nullptr;
    QString pixelFormat, globalName;
    double exposure = 0.0, gain = 0.0, frameRate = 0.0;
    QString appliedPixelFormatOut;   // AH7b：像素格式读回值延到句柄锁外写回
    bool skipPixelFormat = false;
    bool wroteExposure = false, wroteGain = false, wroteFps = false, wrotePf = false;
    {
        // AH7b：所有 m_mutex 保护的量在拿句柄锁**之前**一次性快照。
        // 原实现持 sdk 锁后又在 1096/1106/1116/1145/1153 取 m_mutex，
        // 与 readCameraParams（m_mutex → sdk）构成 AB-BA 死锁。统一锁序：m_mutex → sdk。
        QMutexLocker locker(&m_mutex);
        hCamera = m_hCamera;
        pixelFormat = m_pixelFormat;
        globalName = m_globalCameraName;
        exposure = m_exposureTime;
        gain = m_gain;
        frameRate = m_frameRate;
    }

    if (!hCamera) {
        VFP_DEBUG << "相机句柄为空";
        emit paramsApplyFailed(QStringLiteral("\u76F8\u673A\u53E5\u67C4\u4E3A\u7A7A\uFF0C\u65E0\u6CD5\u5E94\u7528\u53C2\u6570"));
        return;
    }
    // M 复核：整段参数写入（含 Stop/StartGrabbing 与像素格式读回）必须与同句柄
    // 取图串行。句柄锁内不再取 m_mutex，写回延到锁外，消除锁序反转。
    {
    QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(hCamera));

    // 先检查当前 Flow 是否处于连续模式或正在运行
    if (auto ctx = ownerContext() ? ownerContext() : FlowExecutor::currentContext()) {
        FlowMode mode = ctx->flowMode();
        ExecutionState state = ctx->state();
        skipPixelFormat = (mode == FlowMode::Continuous) || (state == ExecutionState::Running);
    }

    // 曝光
    {
        wroteExposure = (MV_CC_SetFloatValue(hCamera, "ExposureTime", static_cast<float>(exposure)) == MV_OK);
    }

    // 增益
    {
        wroteGain = (MV_CC_SetFloatValue(hCamera, "Gain", static_cast<float>(gain)) == MV_OK);
    }

    // 帧率
    {
        int fpsRet = MV_CC_SetFloatValue(hCamera, "AcquisitionFrameRate", static_cast<float>(frameRate));
        wroteFps = (fpsRet == MV_OK);
        if (!wroteFps) {
            VFP_DEBUG << "\u8BBE\u7F6E\u5E27\u7387\u5931\u8D25\uFF08\u90E8\u5206\u76F8\u673A\u4E0D\u652F\u6301\uFF09\uFF0C\u9519\u8BEF\u7801:" << fpsRet;
        }
    }

    // 像素格式
    if (!skipPixelFormat) {
        unsigned int pfVal = GlobalCameraManager::pixelFormatNameToEnum(pixelFormat);
        if (pfVal != 0) {
            // 写入前先停止采集，写入后恢复
            MV_CC_StopGrabbing(hCamera);
            int pfRet = MV_CC_SetEnumValue(hCamera, "PixelFormat", pfVal);
            MV_CC_StartGrabbing(hCamera);
            wrotePf = (pfRet == MV_OK);

            if (wrotePf) {
                // 读回验证
                unsigned int readBack = GlobalCameraManager::readPixelFormatValue(hCamera);
                QString appliedPixelFormat = GlobalCameraManager::pixelFormatEnumToName(readBack);
                if (appliedPixelFormat.isEmpty()) {
                    appliedPixelFormat = pixelFormat;
                }

                // AH7b：m_mutex 写回延到句柄锁外；锁内先用局部值完成设备读回判定。
                appliedPixelFormatOut = appliedPixelFormat;
            } else {
                VFP_DEBUG << "设置像素格式到设备失败，错误码:" << pfRet;
            }
        } else {
            VFP_DEBUG << "未知的像素格式名称:" << pixelFormat;
        }
    }
    } // AH7b：sdk 锁在此释放，下面再做 m_mutex 写回，锁序恒为 m_mutex → sdk

    if (!appliedPixelFormatOut.isEmpty()) {
        {
            QMutexLocker locker(&m_mutex);
            m_pixelFormat = appliedPixelFormatOut;
            m_outputPixelFormat = appliedPixelFormatOut;
        }
        // 更新全局相机缓存：只改 pixelFormat（P5：原实现用默认 CameraParams 整体覆盖，
        // 会把曝光/增益/帧率/触发源全部冲成默认值）
        if (!globalName.isEmpty()) {
            GlobalCameraManager::instance()->updateCameraPixelFormatCache(
                globalName, appliedPixelFormatOut);
        }
        emit paramChanged("pixelFormat", appliedPixelFormatOut);
    }

    QStringList failed;
    if (!wroteExposure) failed << "\u66DD\u5149\u65F6\u95F4";
    if (!wroteGain) failed << "\u589E\u76CA";
    if (!wroteFps) failed << "\u5E27\u7387";
    if (!wrotePf && !skipPixelFormat) failed << "\u50CF\u7D20\u683C\u5F0F";
    if (skipPixelFormat) {
        VFP_DEBUG << "\u5F53\u524D\u4E3A\u8FDE\u7EED\u6A21\u5F0F\u6216\u6D41\u7A0B\u6B63\u5728\u8FD0\u884C\uFF0C\u8DF3\u8FC7\u50CF\u7D20\u683C\u5F0F\u5199\u5165";
    }

    if (failed.isEmpty()) {
        VFP_DEBUG << "\u53C2\u6570\u5E94\u7528\u6210\u529F";
        emit paramsApplied();
    } else {
        QString reason = QStringLiteral("\u53C2\u6570\u5E94\u7528\u5931\u8D25: ")
                         + failed.join(QStringLiteral(", "))
                         + QStringLiteral(" \u5199\u5165\u5931\u8D25");
        VFP_DEBUG << reason;
        emit paramsApplyFailed(reason);
    }
}

QStringList MvsImageSourceNode::detectCamerasInThread()
{
    VFP_DEBUG << "detectCamerasInThread - 使用真实 MVS SDK 枚举设备";
    QStringList cameraList;
    try {
        MV_CC_DEVICE_INFO_LIST stDeviceList;
        memset(&stDeviceList, 0, sizeof(MV_CC_DEVICE_INFO_LIST));
        int nRet = MV_CC_EnumDevices(MV_GIGE_DEVICE | MV_USB_DEVICE, &stDeviceList);
        if (nRet != MV_OK) {
            VFP_DEBUG << "枚举设备失败，错误码:" << nRet;
            return cameraList;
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
            if (!deviceName.isEmpty()) {
                cameraList.append(deviceName);
                VFP_DEBUG << "找到设备:" << deviceName;
            }
        }
    } catch (const std::exception& e) {
        VFP_DEBUG << "检测相机时发生异常:" << e.what();
    } catch (...) {
        VFP_DEBUG << "检测相机时发生未知异常";
    }
    return cameraList;
}

QStringList MvsImageSourceNode::getAvailableCameras()
{
    QStringList cameraList;
    
    // 使用真实 MVS SDK 枚举设备
    try {
        MV_CC_DEVICE_INFO_LIST stDeviceList;
        memset(&stDeviceList, 0, sizeof(MV_CC_DEVICE_INFO_LIST));
        int nRet = MV_CC_EnumDevices(MV_GIGE_DEVICE | MV_USB_DEVICE, &stDeviceList);
        if (nRet != MV_OK) {
            return cameraList;
        }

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
            if (!deviceName.isEmpty()) {
                cameraList.append(deviceName);
            }
        }
    } catch (...) {
        // silently ignore
    }
    
    return cameraList;
}

QStringList MvsImageSourceNode::getGlobalCameras()
{
    GlobalCameraManager *manager = GlobalCameraManager::instance();
    auto cameras = manager->cameras();
    QStringList cameraNames;
    for (auto it = cameras.cbegin(); it != cameras.cend(); ++it) {
        cameraNames.append(it.key());
    }
    return cameraNames;
}

QString MvsImageSourceNode::getGlobalCameraName()
{
    QMutexLocker locker(&m_mutex);
    return m_globalCameraName;
}

void MvsImageSourceNode::setGlobalCameraName(const QString &name)
{
    // K 复核：面板下拉原来直接置 m_cameraOpened=false/m_hCamera=nullptr 并摘 consumer，
    // 既不 closeCamera 也不等 CameraTaskLedger 排空；最后一个 consumer 一摘，对话框
    // 就能拆掉仍有在飞任务的 SDK 句柄。统一走 setParam（先 closeCamera + 排空 + 改登）。
    setParam(QStringLiteral("globalCameraName"), name);

    // M2 复核：原实现紧接着调 readCameraParams()，但 m_hCamera 已被 setParam 置空 ⇒
    // 恒在入口早退，新绑相机的曝光/增益/帧率还是旧缓存。先取新句柄再读。
    if (!name.isEmpty()) {
        void *handle = GlobalCameraManager::instance()->getCameraHandle(name);
        if (handle) {
            {
                QMutexLocker locker(&m_mutex);
                m_hCamera = handle;
                m_cameraOpened = true;
            }
            readCameraParams();   // 内部已按句柄加锁，调用方不再重复持有
        }
    }
    refreshPixelFormatCombo();
}

void MvsImageSourceNode::updateGlobalCameras(const QStringList &cameraNames)
{
    VFP_DEBUG << "updateGlobalCameras cameraNames=" << cameraNames;
    emit globalCamerasUpdated(cameraNames);
}

void MvsImageSourceNode::refreshPixelFormatEnabled()
{
    if (!m_pixelFormatCombo) return;

    bool running = false;
    if (auto ctx = ownerContext() ? ownerContext() : FlowExecutor::currentContext()) {
        FlowMode mode = ctx->flowMode();
        ExecutionState state = ctx->state();
        running = (mode == FlowMode::Continuous) || (state == ExecutionState::Running);
    }

    m_pixelFormatCombo->setEnabled(!running);
    m_pixelFormatCombo->setToolTip(
        running ? QStringLiteral("\u5F53\u524D\u4E3A\u8FDE\u7EED\u6A21\u5F0F\u6216\u6D41\u7A0B\u6B63\u5728\u8FD0\u884C\uFF0C\u6682\u65F6\u65E0\u6CD5\u4FEE\u6539\u50CF\u7D20\u683C\u5F0F")
                : QStringLiteral("\u9009\u62E9\u50CF\u7D20\u683C\u5F0F"));
}

void MvsImageSourceNode::refreshPixelFormatCombo()
{
    if (!m_pixelFormatCombo) return;

    QSignalBlocker blocker(m_pixelFormatCombo);
    m_pixelFormatCombo->clear();

    // 获取当前绑定的全局相机句柄
    QString cameraName;
    {
        QMutexLocker locker(&m_mutex);
        cameraName = m_globalCameraName;
    }

    void *hCam = nullptr;
    if (!cameraName.isEmpty()) {
        hCam = GlobalCameraManager::instance()->getCameraHandle(cameraName);
    }

    QList<QPair<QString, unsigned int>> formats = GlobalCameraManager::getSupportedPixelFormats(hCam);
    for (const auto &pair : formats) {
        m_pixelFormatCombo->addItem(pair.first, pair.second);
    }

    if (formats.isEmpty()) {
        m_pixelFormatCombo->setEnabled(false);
        return;
    }

    // 尝试从硬件读取当前像素格式并选中
    QString currentPf;
    if (hCam) {
        QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(hCam));
        unsigned int curEnum = GlobalCameraManager::readPixelFormatValue(hCam);
        currentPf = GlobalCameraManager::pixelFormatEnumToName(curEnum);
    }

    if (currentPf.isEmpty()) {
        QMutexLocker locker(&m_mutex);
        currentPf = m_pixelFormat;
    }

    int idx = m_pixelFormatCombo->findText(currentPf);
    if (idx >= 0) {
        m_pixelFormatCombo->setCurrentIndex(idx);
    }

    VisionWorkbenchStyle::markComboDirty(m_pixelFormatCombo, false);
}

void MvsImageSourceNode::setFilePath(const QString &path)
{
    // P10 复核：公开接口此前只写 m_filePath、不切模式，外部脚本/API 设路径后节点仍停在
    // CAMERA 静默读不出图。统一委托 setParam（切 LOCAL_FILE + 刷列表），与面板同义。
    setParam(QStringLiteral("filePath"), path);
}

QString MvsImageSourceNode::getFilePath() const
{
    return m_filePath;
}

QStringList MvsImageSourceNode::localImageFiles() const
{
    QMutexLocker locker(&m_mutex);
    return m_imageFiles;
}

bool MvsImageSourceNode::isLocalFolderMode() const
{
    QMutexLocker locker(&m_mutex);
    if (m_sourceType != LOCAL_FILE)
        return false;
    QFileInfo info(ProjectPaths::resolveExecutionPath(m_filePath));
    return info.isDir();
}

int MvsImageSourceNode::currentLocalImageIndex() const
{
    QMutexLocker locker(&m_mutex);
    return m_currentImageIndex;
}

void MvsImageSourceNode::setAdvanceThisRound(bool enabled)
{
    QMutexLocker locker(&m_mutex);
    m_allowAutoAdvance = enabled;
}

void MvsImageSourceNode::setLocalImageIndex(int index)
{
    {
        QMutexLocker locker(&m_mutex);
        if (m_imageFiles.isEmpty())
            return;
        m_currentImageIndex = qBound(0, index, m_imageFiles.size() - 1);
        m_displayImageIndex = m_currentImageIndex;
    }
    emit thumbnailUpdated();
}

void MvsImageSourceNode::clearLocalImages()
{
    {
        QMutexLocker locker(&m_mutex);
        m_imageFiles.clear();
        m_currentImageIndex = 0;
        m_filePath.clear();
        // P10 复核：清空后回到相机源，避免仍停在本地模式却无图可
        m_sourceType = CAMERA;
        m_isDirectory = false;
    }
    emit thumbnailUpdated();
    emit paramChanged(QStringLiteral("filePath"), QString());
}

bool MvsImageSourceNode::addLocalImageFiles(const QStringList &files)
{
    {
        QMutexLocker locker(&m_mutex);
        // 与 ImageReadNode 同口径：显式清单直接成为本地序列（多图/单选文件都走这里）
        m_sourceType = LOCAL_FILE;
        m_isDirectory = false;
        // AH6d：清单与 filePath 是两种互斥形态，必须清掉旧路径，
        // 否则 toJson 同时写两者、reviewScenes/打包器还会去处理那个旧路径。
        m_filePath.clear();
        QStringList valid;
        for (const QString &f : files) {
            if (f.trimmed().isEmpty())
                continue;
            // 先按方案锚解析相对形态，再校验真实文件与后缀，顺序反了会误丢相对路径
            const QString resolved = ProjectPaths::resolveExecutionPath(f.trimmed());
            const QFileInfo info(resolved);
            if (!info.isFile())
                continue;
            static const QStringList kImageSuffixes{"bmp", "jpg", "jpeg", "png", "tif", "tiff"};
            if (!kImageSuffixes.contains(info.suffix().toLower()))
                continue;
            valid.append(resolved);
        }
        if (valid.isEmpty())
            return false;
        m_imageFiles = valid;
        m_currentImageIndex = 0;
    }
    emit thumbnailUpdated();
    emit paramChanged(QStringLiteral("filePath"), QString());
    return true;
}

bool MvsImageSourceNode::setLocalImageFiles(const QStringList &files)
{
    {
        QMutexLocker locker(&m_mutex);
        m_sourceType = LOCAL_FILE;
        m_isDirectory = false;
        m_filePath.clear();
        if (files.isEmpty())
            return false;
        m_imageFiles = files;
        m_currentImageIndex = 0;
    }
    emit thumbnailUpdated();
    emit paramChanged(QStringLiteral("filePath"), QString());
    return true;
}

bool MvsImageSourceNode::isLocalFileSource() const
{
    QMutexLocker locker(&m_mutex);
    return m_sourceType == LOCAL_FILE;
}

QString MvsImageSourceNode::name() const
{
    return QStringLiteral("MVS\u56FE\u50CF\u6E90");
}

NodeBase::NodeType MvsImageSourceNode::type() const
{
    return IMAGE_ACQUISITION;
}

bool MvsImageSourceNode::execute()
{
    return HalconNode::execute();
}

QString MvsImageSourceNode::getSelectedCamera()
{
    QMutexLocker locker(&m_mutex);
    return m_cameraName;
}

void MvsImageSourceNode::setSelectedCamera(const QString &camera)
{
    {
        QMutexLocker locker(&m_mutex);
        m_cameraName = camera;
    }
    emit paramChanged("cameraName", camera);
}

bool MvsImageSourceNode::isCameraOpen()
{
    QMutexLocker locker(&m_mutex);
    return m_cameraOpened;
}

QWidget *MvsImageSourceNode::createParamPanel()
{
    // AH7h：面板与节点生命周期可交错（节点先删、面板 WA_DeleteOnClose 后删），
    // 所有捕获 this 的槽以 QPointer 守卫，节点先行析构时直接退让。
    QPointer<MvsImageSourceNode> selfGuard(this);
    QWidget *panel = new QWidget();
    QVBoxLayout *layout = new QVBoxLayout(panel);

    // ── 图像源类型 ──
    QLabel *typeLabel = new QLabel(QStringLiteral("\u56FE\u50CF\u6E90\u7C7B\u578B:"));
    QComboBox *typeCombo = new QComboBox();
    typeCombo->addItem(QStringLiteral("\u672C\u5730\u6587\u4EF6"), LOCAL_FILE);
    typeCombo->addItem(QStringLiteral("\u76F8\u673A"), CAMERA);
    typeCombo->setCurrentIndex(m_sourceType);
    layout->addWidget(typeLabel);
    layout->addWidget(typeCombo);

    // ── 本地相机选择 ──
    QLabel *cameraLabel = new QLabel(QStringLiteral("\u672C\u5730\u76F8\u673A:"));
    QComboBox *cameraCombo = new QComboBox();
    cameraCombo->setObjectName("cameraCombo");
    layout->addWidget(cameraLabel);
    layout->addWidget(cameraCombo);

    // P5：连接状态指示——断线/开关相机此前在面板上零反馈，用户只能从日志猜。
    QLabel *cameraStateLabel = new QLabel();
    cameraStateLabel->setObjectName(QStringLiteral("cameraStateLabel"));
    auto refreshCameraStateLabel = [this, cameraStateLabel]() {
        const bool opened = m_cameraOpened && m_hCamera;
        cameraStateLabel->setText(opened ? QStringLiteral("\u25CF \u76F8\u673A\u5DF2\u8FDE\u63A5")
                                         : QStringLiteral("\u25CB \u76F8\u673A\u672A\u8FDE\u63A5"));
        cameraStateLabel->setStyleSheet(opened ? QStringLiteral("color: #4CAF50;")
                                               : QStringLiteral("color: #F44336;"));
    };
    refreshCameraStateLabel();
    layout->addWidget(cameraStateLabel);
    // cameraChanged 是 manager 的信号（全局相机名/设备绑定变化）；本节点还有自己的
    // cameraStatusChanged（connect/disconnect 结果）。两者都刷标签。
    QObject::connect(GlobalCameraManager::instance(), &GlobalCameraManager::cameraStatusChanged,
                     panel, [this, selfGuard, refreshCameraStateLabel](const QString &name, bool) {
        if (!selfGuard) return;
        if (name == m_globalCameraName) refreshCameraStateLabel();
    });
    QObject::connect(this, &MvsImageSourceNode::cameraStatusChanged, panel,
                     [refreshCameraStateLabel]() { refreshCameraStateLabel(); });

    auto refillCameraCombo = [cameraCombo, this](const QString &trySelect) {
        cameraCombo->clear();
        QStringList cameras = getAvailableCameras();
        if (cameras.isEmpty()) {
            cameraCombo->addItem(QStringLiteral("\u672A\u68C0\u6D4B\u5230\u76F8\u673A"), "");
        } else {
            cameraCombo->addItem(QStringLiteral("\u8BF7\u9009\u62E9\u76F8\u673A"), "");
            for (const QString &cam : cameras) {
                cameraCombo->addItem(cam, cam);
            }
        }
        if (!trySelect.isEmpty()) {
            int idx = cameraCombo->findText(trySelect);
            if (idx >= 0) cameraCombo->setCurrentIndex(idx);
        }
    };

    // ── 刷新按钮 ──
    QPushButton *detectButton = new QPushButton(QStringLiteral("\u5237\u65B0\u76F8\u673A\u5217\u8868"));
    layout->addWidget(detectButton);

    QPushButton *openCfgButton = new QPushButton(QStringLiteral("\u6253\u5F00\u300CMVS\u76F8\u673A\u914D\u7F6E\u300D\u2026"));
    openCfgButton->setToolTip(QStringLiteral("\u4E0E\u83DC\u5355 \u65B9\u6848\u2192MVS\u76F8\u673A\u914D\u7F6E \u76F8\u540C\u5BF9\u8BDD\u6846"));
    layout->addWidget(openCfgButton);

    // ── 文件路径 ──
    QLabel *fileLabel = new QLabel(QStringLiteral("\u6587\u4EF6\u8DEF\u5F84:"));
    QLineEdit *fileEdit = new QLineEdit(m_filePath);
    fileEdit->setObjectName("filePathEdit");
    QPushButton *browseButton = new QPushButton(QStringLiteral("\u9009\u6587\u4EF6\u5939\u2026"));
    browseButton->setToolTip(QStringLiteral("选择一个文件夹，按文件名排序逐张读取"));
    QPushButton *pickFilesButton = new QPushButton(QStringLiteral("\u6846\u9009\u56FE\u50CF\u2026"));
    pickFilesButton->setToolTip(QStringLiteral("可一次多选若干图像文件，不必把它们放进同一个文件夹"));
    QHBoxLayout *fileLayout = new QHBoxLayout();
    fileLayout->addWidget(fileEdit);
    fileLayout->addWidget(browseButton);
    fileLayout->addWidget(pickFilesButton);
    layout->addWidget(fileLabel);
    layout->addLayout(fileLayout);

    // ── 全局相机绑定 ──
    auto refillGlobalCombo = [](QComboBox *cb, const QString &tryPreserve) {
        cb->clear();
        cb->addItem(QStringLiteral("\u65E0"), QString());
        auto cameras = GlobalCameraManager::instance()->cameras();
        for (auto it = cameras.cbegin(); it != cameras.cend(); ++it) {
            cb->addItem(it.key(), it.key());
        }
        const QString target = tryPreserve.isEmpty()
            ? QString() : tryPreserve;
        const int idx = cb->findText(target);
        if (idx >= 0) {
            cb->setCurrentIndex(idx);
        }
    };

    QGroupBox *bindGroup =
        new QGroupBox(QStringLiteral("\u7ED1\u5B9A\u5168\u5C40\u76F8\u673A\u5B9E\u4F8B\uFF08\u5171\u7528\u83DC\u5355\u4E2D\u5DF2\u914D\u7F6E\u7684\u53E5\u67C4\uFF09"));
    QVBoxLayout *bindLay = new QVBoxLayout(bindGroup);
    QLabel *hint = new QLabel(
        QStringLiteral("\u8BF7\u5148\u5728\u83DC\u5355 <b>\u65B9\u6848 \u2192 MVS\u76F8\u673A\u914D\u7F6E</b> \u4E2D\u4E3A Camera1\uFF5ECamera8 \u9009\u62E9\u7269\u7406\u8BBE\u5907\u3001"
                       "\u7ED1\u5B9A\u5E76\u6253\u5F00\uFF1B\u672C\u5DE5\u5177\u4EC5\u4ECE\u5217\u8868\u4E2D<strong>\u5F15\u7528</strong>\u8BE5\u5B9E\u4F8B\uFF0C\u4E0D\u518D\u5355\u72EC\u5EFA\u4E00\u5957\u8BBE\u5907\u63A5\u53E3\u3002"));
    hint->setWordWrap(true);
    hint->setTextFormat(Qt::RichText);

    QLabel *globalCameraLabel = new QLabel(QStringLiteral("\u9009\u7528\u5168\u5C40\u76F8\u673A:"));
    QComboBox *globalCameraCombo = new QComboBox();
    globalCameraCombo->setObjectName("globalCameraCombo");
    globalCameraCombo->setToolTip(
        QStringLiteral("\u5BF9\u5E94 GlobalCameraManager \u4E2D\u7684\u547D\u540D\u69FD\u4F4D\uFF1B\u91C7\u96C6\u65F6\u4F7F\u7528 getCameraHandle(\u540D\u79F0)"));

    QString currentCamera = getGlobalCameraName();
    refillGlobalCombo(globalCameraCombo, currentCamera);

    QHBoxLayout *bindBtnRow = new QHBoxLayout();
    QPushButton *openGlobalCfgBtn = new QPushButton(QStringLiteral("\u6253\u5F00\u300CMVS\u76F8\u673A\u914D\u7F6E\u300D\u2026"));
    openGlobalCfgBtn->setToolTip(QStringLiteral("\u4E0E\u83DC\u5355 \u65B9\u6848\u2192MVS\u76F8\u673A\u914D\u7F6E \u76F8\u540C\u5BF9\u8BDD\u6846"));
    QPushButton *refreshGlobalCamerasButton = new QPushButton(QStringLiteral("\u5237\u65B0\u5217\u8868"));
    bindBtnRow->addWidget(openGlobalCfgBtn);
    bindBtnRow->addWidget(refreshGlobalCamerasButton);

    bindLay->addWidget(hint);
    bindLay->addWidget(globalCameraLabel);
    bindLay->addWidget(globalCameraCombo);
    bindLay->addLayout(bindBtnRow);
    layout->addWidget(bindGroup);
    
    // 曝光时间
    QLabel *exposureLabel = new QLabel("\u66DD\u5149\u65F6\u95F4 (\u03BCs):");
    QLineEdit *exposureEdit = new QLineEdit(QString::number(getParam("exposureTime").toDouble()));
    exposureEdit->setObjectName("exposureEdit");
    layout->addWidget(exposureLabel);
    layout->addWidget(exposureEdit);
    
    // 增益
    QLabel *gainLabel = new QLabel("\u589E\u76CA:");
    QLineEdit *gainEdit = new QLineEdit(QString::number(getParam("gain").toDouble()));
    gainEdit->setObjectName("gainEdit");
    layout->addWidget(gainLabel);
    layout->addWidget(gainEdit);
    
    // 帧率
    QLabel *frameRateLabel = new QLabel("\u5E27\u7387:");
    QLineEdit *frameRateEdit = new QLineEdit(QString::number(getParam("frameRate").toDouble()));
    frameRateEdit->setObjectName("frameRateEdit");
    layout->addWidget(frameRateLabel);
    layout->addWidget(frameRateEdit);
    
    // 像素格式
    QLabel *pixelFormatLabel = new QLabel("\u50CF\u7D20\u683C\u5F0F:");
    QComboBox *pixelFormatCombo = new QComboBox();
    pixelFormatCombo->setObjectName("pixelFormatCombo");
    m_pixelFormatCombo = pixelFormatCombo;
    // AH7a：面板销毁时 QPointer 自动置空；再接 destroyed 兜底（同步清引用，避免
    // 其它 MVS 节点的 refreshAllMvsPixelFormats 在销毁间隙解引用悬垂控件）。
    connect(pixelFormatCombo, &QObject::destroyed, this, [this]() {
        m_pixelFormatCombo.clear();
    });
    refreshPixelFormatCombo(); // 根据当前绑定的全局相机填充
    pixelFormatCombo->setCurrentText(getParam("pixelFormat").toString());
    layout->addWidget(pixelFormatLabel);
    layout->addWidget(pixelFormatCombo);

    // OP-040：FlowMode 兼容开关（旧方案缺键 → 不跟随，保持节点自身触发模式）
    QCheckBox *followFlowModeCheck = new QCheckBox(QStringLiteral("跟随流程运行模式（推荐）"));
    followFlowModeCheck->setObjectName("followFlowModeCheck");
    followFlowModeCheck->setToolTip(QStringLiteral("勾选：相机触发模式随工具栏流程运行模式（连续/软触发/硬触发）切换；取消：保持本节点自身触发模式（兼容旧方案）"));
    followFlowModeCheck->setChecked(getParam("followFlowMode").toBool());
    layout->addWidget(followFlowModeCheck);

    // OP-040/EXEC-204：采集方式（新节点默认 SDK 回调入队，本地与全局相机均支持；
    // 旧方案缺 acquisitionMode 键时保持同步拉帧；同步拉帧为可回退选项）
    QLabel *acquisitionModeLabel = new QLabel(QStringLiteral("采集方式:"));
    QComboBox *acquisitionModeCombo = new QComboBox();
    acquisitionModeCombo->setObjectName("acquisitionModeCombo");
    acquisitionModeCombo->addItem(QStringLiteral("同步拉帧（回退）"), 0);
    acquisitionModeCombo->addItem(QStringLiteral("SDK 回调入队（默认）"), 1);
    acquisitionModeCombo->setCurrentIndex(getParam("acquisitionMode").toInt() == 1 ? 1 : 0);
    layout->addWidget(acquisitionModeLabel);
    layout->addWidget(acquisitionModeCombo);
    
    QPushButton *applyParamsButton = new QPushButton(QStringLiteral("\u5E94\u7528\u53C2\u6570\u5230\u76F8\u673A\uFF08\u7ECF\u5168\u5C40\u7BA1\u7406\u5668\uFF09"));
    applyParamsButton->setStyleSheet(VisionWorkbenchStyle::buttonSuccessStyle());
    layout->addWidget(applyParamsButton);

    // 参数应用状态提示
    QLabel *applyStatusLabel = new QLabel();
    applyStatusLabel->setWordWrap(true);
    applyStatusLabel->setVisible(false);
    layout->addWidget(applyStatusLabel);

    // 脏标记追踪
    auto clearDirty = [exposureEdit, gainEdit, frameRateEdit, pixelFormatCombo]() {
        VisionWorkbenchStyle::markInputDirty(exposureEdit, false);
        VisionWorkbenchStyle::markInputDirty(gainEdit, false);
        VisionWorkbenchStyle::markInputDirty(frameRateEdit, false);
        VisionWorkbenchStyle::markComboDirty(pixelFormatCombo, false);
    };

    // 反向联动
    connect(this, &MvsImageSourceNode::paramChanged, panel,
            [clearDirty, exposureEdit, gainEdit, frameRateEdit, pixelFormatCombo,
             followFlowModeCheck, acquisitionModeCombo](
                const QString &name, const QVariant &value) {
        QSignalBlocker b1(exposureEdit);
        QSignalBlocker b2(gainEdit);
        QSignalBlocker b3(frameRateEdit);
        QSignalBlocker b4(pixelFormatCombo);
        QSignalBlocker b5(followFlowModeCheck);
        QSignalBlocker b6(acquisitionModeCombo);
        if (name == "exposureTime")
            exposureEdit->setText(QString::number(value.toDouble()));
        else if (name == "gain")
            gainEdit->setText(QString::number(value.toDouble()));
        else if (name == "frameRate")
            frameRateEdit->setText(QString::number(value.toDouble()));
        else if (name == "pixelFormat") {
            const int idx = pixelFormatCombo->findText(value.toString());
            if (idx >= 0) pixelFormatCombo->setCurrentIndex(idx);
        } else if (name == "followFlowMode") {
            followFlowModeCheck->setChecked(value.toBool());
        } else if (name == "acquisitionMode") {
            const int idx = acquisitionModeCombo->findData(value.toInt() == 1 ? 1 : 0);
            if (idx >= 0) acquisitionModeCombo->setCurrentIndex(idx);
        }
        clearDirty();
    }, Qt::QueuedConnection);

    // 应用成功 → 清除脏标记 + 绿色提示 3 秒后隐藏
    connect(this, &MvsImageSourceNode::paramsApplied, panel, [=]() {
        if (!selfGuard) return;
        clearDirty();
        applyStatusLabel->setStyleSheet("color: #4CAF50; font-weight: bold;");
        applyStatusLabel->setText(QStringLiteral("\u2714 \u53C2\u6570\u5E94\u7528\u6210\u529F"));
        applyStatusLabel->setVisible(true);
        QTimer::singleShot(3000, applyStatusLabel, [=]() {
            applyStatusLabel->setVisible(false);
        });
    });

    // 应用失败 → 显示红色错误
    connect(this, &MvsImageSourceNode::paramsApplyFailed, panel, [=](const QString &reason) {
        applyStatusLabel->setStyleSheet("color: #F44336; font-weight: bold;");
        applyStatusLabel->setText(QStringLiteral("\u2716 ") + reason);
        applyStatusLabel->setVisible(true);
    });

    // 各项输入的文本修改 → 标记脏
    connect(exposureEdit, &QLineEdit::textChanged, panel, [exposureEdit]() {
        VisionWorkbenchStyle::markInputDirty(exposureEdit, true);
    });
    connect(gainEdit, &QLineEdit::textChanged, panel, [gainEdit]() {
        VisionWorkbenchStyle::markInputDirty(gainEdit, true);
    });
    connect(frameRateEdit, &QLineEdit::textChanged, panel, [frameRateEdit]() {
        VisionWorkbenchStyle::markInputDirty(frameRateEdit, true);
    });
    connect(pixelFormatCombo, &QComboBox::currentTextChanged, panel, [pixelFormatCombo]() {
        VisionWorkbenchStyle::markComboDirty(pixelFormatCombo, true);
    });

    // 应用按钮 → 收集参数并写入
    connect(applyParamsButton, &QPushButton::clicked, panel, [=]() {
        if (!selfGuard) return;
        {
            QMutexLocker locker(&m_mutex);
            m_exposureTime = exposureEdit->text().toDouble();
            m_gain = gainEdit->text().toDouble();
            m_frameRate = frameRateEdit->text().toDouble();
            m_pixelFormat = pixelFormatCombo->currentText();
        }
        applyCameraParams();
    });

    // OP-040：FlowMode 兼容开关 / 采集方式
    connect(followFlowModeCheck, &QCheckBox::toggled, panel, [this, selfGuard](bool checked) {
        if (!selfGuard) return;
        setParam("followFlowMode", checked);
    });
    connect(acquisitionModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), panel,
            [this, selfGuard, acquisitionModeCombo](int index) {
        if (!selfGuard) return;
        setParam("acquisitionMode", acquisitionModeCombo->itemData(index).toInt());
    });

    // 全局相机选择变更
    connect(globalCameraCombo, &QComboBox::currentTextChanged, panel, [=](const QString &text) {
        if (!selfGuard) return;
        QString camName = (text == QStringLiteral("\u65E0")) ? QString() : text;
        setGlobalCameraName(camName);
        refreshPixelFormatCombo();
    });

    // 全局相机刷新
    connect(refreshGlobalCamerasButton, &QPushButton::clicked, panel, [=]() {
        if (!selfGuard) return;
        QString oldCamera = getGlobalCameraName();
        refillGlobalCombo(globalCameraCombo, oldCamera);
    });

    // 打开 MVS 相机配置对话框
    connect(openGlobalCfgBtn, &QPushButton::clicked, panel, [=]() {
        if (!selfGuard) return;
        GlobalCameraDialog dialog;
        if (dialog.exec() == QDialog::Accepted) {
            refillGlobalCombo(globalCameraCombo, getGlobalCameraName());
        }
    });

    // 打开 MVS 相机配置对话框（参数面板内的按钮）
    connect(openCfgButton, &QPushButton::clicked, panel, [=]() {
        if (!selfGuard) return;
        GlobalCameraDialog dialog;
        if (dialog.exec() == QDialog::Accepted) {
            refillGlobalCombo(globalCameraCombo, getGlobalCameraName());
        }
    });

    // 类型切换
    connect(typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), panel, [=](int index) {
        if (!selfGuard) return;
        setParam("sourceType", index);
        cameraCombo->setVisible(index == CAMERA);
        cameraLabel->setVisible(index == CAMERA);
        detectButton->setVisible(index == CAMERA);
        fileLabel->setVisible(index == LOCAL_FILE);
        fileEdit->setVisible(index == LOCAL_FILE);
        fileLayout->parentWidget() ? void() : void();
        browseButton->setVisible(index == LOCAL_FILE);
        pickFilesButton->setVisible(index == LOCAL_FILE);
    });

    // 本地相机选择
    connect(cameraCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), panel, [=](int index) {
        if (!selfGuard) return;
        QString cam = cameraCombo->itemData(index).toString();
        if (!cam.isEmpty()) {
            setSelectedCamera(cam);
        }
    });

    // 刷新相机检测（P5：旧实现起了后台任务却丢弃结果，3 秒后只把按钮文字改回去，
    // 列表根本不更新。用户主动点刷新，同步枚举 + 立即回填，短暂忙碌是可接受的）
    connect(detectButton, &QPushButton::clicked, panel, [=]() {
        if (!selfGuard) return;
        detectButton->setEnabled(false);
        detectButton->setText(QStringLiteral("\u6B63\u5728\u68C0\u6D4B\u2026"));
        QPointer<MvsImageSourceNode> selfGuardAtClick(this);   // 点击时再取一次，覆盖排队窗口
        QTimer::singleShot(0, panel, [=]() {
            if (!selfGuard || !selfGuardAtClick) return;
            refillCameraCombo(m_cameraName);   // 真正重新枚举并回填下拉
            detectButton->setEnabled(true);
            detectButton->setText(QStringLiteral("\u5237\u65B0\u76F8\u673A\u5217\u8868"));
        });
    });

    // AH6f：手输路径（单文件/文件夹/相对路径）必须真的写入节点，原实现无任何绑定，
    // 输入框是死的——用户回车后参数与图清单都不变。
    connect(fileEdit, &QLineEdit::editingFinished, panel, [=]() {
        if (!selfGuard) return;
        const QString typed = fileEdit->text().trimmed();
        if (typed == getFilePath())
            return;
        if (!typed.isEmpty()) {
            // AH6l：手输路径必须真实存在（先按方案锚解析再判），否则当场提醒且不提交，
            // 避免"参数看着填了、执行才判红"。
            const QFileInfo info(ProjectPaths::resolveExecutionPath(typed));
            if (!info.isFile() && !info.isDir()) {
                QMessageBox::warning(panel, QStringLiteral("路径无效"),
                                     QStringLiteral("图像路径不存在或不是文件/文件夹：%1").arg(typed));
                fileEdit->setText(getFilePath());
                return;
            }
        }
        QString stored = typed;
        if (!typed.isEmpty())
            stored = ProjectPaths::makeSchemeRelativeIfInside(
                ProjectPaths::currentSchemeFilePath(), typed);
        fileEdit->setText(stored);
        setFilePath(stored);
    });

    // 选文件夹（逐张读取）
    connect(browseButton, &QPushButton::clicked, panel, [=]() {
        if (!selfGuard) return;
        QString path = QFileDialog::getExistingDirectory(panel,
            QStringLiteral("\u9009\u62E9\u56FE\u50CF\u6587\u4EF6\u5939"));
        if (!path.isEmpty()) {
            /// 179 行：方案目录内拾取换相对形态（列表刷新按执行锚定解析）
            path = ProjectPaths::makeSchemeRelativeIfInside(ProjectPaths::currentSchemeFilePath(), path);
            fileEdit->setText(path);
            setFilePath(path);
        }
    });

    // AH6g：框选多张图像（不必是文件夹本身），与主窗口"添加图片"同一契约
    connect(pickFilesButton, &QPushButton::clicked, panel, [=]() {
        if (!selfGuard) return;
        const QString startDir = QFileInfo(
            ProjectPaths::resolveExecutionPath(getFilePath())).absolutePath();
        const QStringList files = QFileDialog::getOpenFileNames(
            panel, QStringLiteral("\u6846\u9009\u56FE\u50CF\u6587\u4EF6"), startDir,
            QString::fromUtf8(imageFileDialogFilter()));
        if (files.isEmpty())
            return;
        if (!addLocalImageFiles(files)) {
            QMessageBox::warning(panel, QStringLiteral("\u5931\u8D25"),
                                 QStringLiteral("\u6240\u9009\u6587\u4EF6\u4E0D\u53EF\u8BFB\u6216\u4E0D\u662F\u56FE\u50CF"));
            return;
        }
        fileEdit->clear();   // 清单形态不再用 filePath
    });

    // 初始可见性
    cameraCombo->setVisible(m_sourceType == CAMERA);
    cameraLabel->setVisible(m_sourceType == CAMERA);
    detectButton->setVisible(m_sourceType == CAMERA);
    fileLabel->setVisible(m_sourceType == LOCAL_FILE);
    fileEdit->setVisible(m_sourceType == LOCAL_FILE);
    browseButton->setVisible(m_sourceType == LOCAL_FILE);
    pickFilesButton->setVisible(m_sourceType == LOCAL_FILE);

    // 初始填充本地相机
    refillCameraCombo(m_cameraName);

    // 初始检测相机
    // U-20 补强（2026-11-10）：context=panel 只保护面板，节点可能先被 removeNode 销毁；
    // 本文件后台任务早已用 QPointer 保护节点，此处漏了守卫。
    QPointer<MvsImageSourceNode> selfGuardForInit(this);
    QTimer::singleShot(500, panel, [=]() {
        if (!selfGuard || !selfGuardForInit) return;
        QStringList cameras = getAvailableCameras();
        if (!cameras.isEmpty()) {
            refillCameraCombo(m_cameraName);
        }
    });

    // 响应全局相机刷新结果
    connect(this, &MvsImageSourceNode::globalCamerasUpdated, panel, [=](const QStringList &cameraNames) {
        if (!selfGuard) return;
        refillGlobalCombo(globalCameraCombo, getGlobalCameraName());
    });

    refreshPixelFormatEnabled();
    layout->addStretch();
    return panel;
}

void MvsImageSourceNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;

    QLineEdit *exposureEdit = panel->findChild<QLineEdit*>("exposureEdit");
    QLineEdit *gainEdit = panel->findChild<QLineEdit*>("gainEdit");
    QLineEdit *frameRateEdit = panel->findChild<QLineEdit*>("frameRateEdit");
    QComboBox *pixelFormatCombo = panel->findChild<QComboBox*>("pixelFormatCombo");
    QComboBox *cameraCombo = panel->findChild<QComboBox*>("cameraCombo");
    QCheckBox *followFlowModeCheck = panel->findChild<QCheckBox*>("followFlowModeCheck");
    QComboBox *acquisitionModeCombo = panel->findChild<QComboBox*>("acquisitionModeCombo");

    if (exposureEdit) exposureEdit->setText(QString::number(m_exposureTime));
    if (gainEdit) gainEdit->setText(QString::number(m_gain));
    if (frameRateEdit) frameRateEdit->setText(QString::number(m_frameRate));
    if (pixelFormatCombo) {
        QSignalBlocker blocker(pixelFormatCombo);
        int idx = pixelFormatCombo->findText(m_pixelFormat);
        if (idx >= 0) pixelFormatCombo->setCurrentIndex(idx);
    }
    if (followFlowModeCheck) {
        QSignalBlocker blocker(followFlowModeCheck);
        followFlowModeCheck->setChecked(m_followFlowMode);
    }
    if (acquisitionModeCombo) {
        QSignalBlocker blocker(acquisitionModeCombo);
        const int idx = acquisitionModeCombo->findData(m_acquisitionMode == 1 ? 1 : 0);
        if (idx >= 0) acquisitionModeCombo->setCurrentIndex(idx);
    }

    refreshPixelFormatEnabled();
}

bool MvsImageSourceNode::tryAutoReconnect()
{
    ++m_consecutiveGrabFailures;

    // 节流：距上次重连不足 3 秒则等待（避免断开时高频重试风暴）
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    constexpr qint64 kReconnectIntervalMs = 3000;
    if (now - m_lastReconnectMs < kReconnectIntervalMs) {
        return false;
    }
    // 最多连续重连 3 次；若 3 次仍失败，重置节流等待下次触发
    if (m_consecutiveGrabFailures > 3) {
        m_consecutiveGrabFailures = 1;
        m_lastReconnectMs = now;
        return false;
    }

    m_lastReconnectMs = now;
    VFP_DEBUG << "相机取图失败，尝试自动重连 (第" << m_consecutiveGrabFailures << "次)...";

    // AH7d：该回调在取图工作线程，m_globalCameraName 由 GUI 线程持锁写，
    // 必须先快照再使用，否则隐式共享 QString 并发读/写是 UB（还可能拿错相机名）。
    QString cam, consumerId;
    {
        QMutexLocker locker(&m_mutex);
        cam = m_globalCameraName;
        consumerId = m_cameraConsumerId;
    }

    // 仅在未使用全局相机时自动重连本地相机
    if (!cam.isEmpty()) {
        // 全局相机：请求 GlobalCameraManager 重新打开
        GlobalCameraManager *gcm = GlobalCameraManager::instance();
        if (gcm->isCameraOpen(cam)) {
            // AH7f：唯一消费者判定与强拆必须原子，否则判定后另一节点登记拿到旧句柄
            // 就会被这里拆掉（UAF）。GCM 在消费者锁内完成"检查+关闭"。
            if (!gcm->closeIfSoleConsumer(cam, consumerId)) {
                VFP_DEBUG << "全局相机不是本节点独占，跳过自动重连（不拆共享句柄）:"
                          << cam << "me:" << consumerId;
                return false;
            }
            QThread::msleep(300);
        }
        gcm->openCamera(cam);
        void *handle = gcm->getCameraHandle(cam);
        {
            QMutexLocker locker(&m_mutex);
            m_hCamera = handle;
            m_cameraOpened = (handle != nullptr);
        }
        return m_cameraOpened;
    }

    // 本地相机：销毁句柄后重新打开
    {
        QMutexLocker locker(&m_mutex);
        if (m_hCamera) {
            QMutexLocker sdkLock(&GlobalCameraManager::sdkMutexFor(m_hCamera));
            if (m_callbackRegistered.exchange(false, std::memory_order_acq_rel))
                MV_CC_RegisterImageCallBackEx(m_hCamera, nullptr, nullptr);
            MV_CC_StopGrabbing(m_hCamera);
            MV_CC_CloseDevice(m_hCamera);
            MV_CC_DestroyHandle(m_hCamera);
            m_hCamera = nullptr;
            m_cameraOpened = false;
            m_callbackFailedHandle.store(nullptr, std::memory_order_release);
        }
    }
    // 打开流程走后台线程（避免阻塞流程执行线程）
    QThreadPool::globalInstance()->start(new CameraOperationTask(this, CameraOperationTask::OpenCamera));
    QThread::msleep(500);
    return m_cameraOpened;
}
