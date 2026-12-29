#include "CameraIoNode.h"
#include "GlobalCameraManager.h"
#include "AppLog.h"
#include <QWidget>

CameraIoNode::CameraIoNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("相机IO控制"));
    m_type = NodeBase::OUTPUT;
    m_consumerId = QStringLiteral("camio_%1")
                       .arg(QString::number(reinterpret_cast<quintptr>(this), 16));
}

CameraIoNode::~CameraIoNode()
{
    syncCameraConsumer(QString());   // 撤销 consumer 门闸登记
}

void CameraIoNode::syncCameraConsumer(const QString &name)
{
    const QString next = name.trimmed();
    if (next == m_registeredCamera)
        return;
    GlobalCameraManager *gcm = GlobalCameraManager::instance();
    if (!m_registeredCamera.isEmpty())
        gcm->markCameraUnused(m_registeredCamera, m_consumerId);
    m_registeredCamera = next;
    if (!next.isEmpty())
        gcm->markCameraUsed(next, m_consumerId);
}

void CameraIoNode::setParam(const QString &name, const QVariant &value)
{
    HalconNode::setParam(name, value);
    if (name == QStringLiteral("cameraName"))
        syncCameraConsumer(value.toString());
}

void CameraIoNode::init()
{
    // B2：IO 控制不消费图像。旧实现靠 HalconNode::init() 多带一个"输入图像"端口，
    // 单输入契约下画布会出现 2 个点（值/执行之外还多一个图像）——这里不调基类 init，
    // 只保留 1 个真实输入「执行」，写值改为逻辑槽（订阅绑定注入）。
    addInputPort(QStringLiteral("执行"), PortDataType::Any);   // 0：执行/串接
    addInputSlot(QStringLiteral("值"), PortDataType::Bool);      // 1：写值（可订阅）
    // 输出：值（Bool 回读/写入值）；成功（Bool）；错误（String）
    addOutputPort(QStringLiteral("值"), PortDataType::Bool);
    addOutputPort(QStringLiteral("成功"), PortDataType::Bool);
    addOutputPort(QStringLiteral("错误"), PortDataType::String);
    registerParams({
        makeStringParam(QStringLiteral("cameraName"), QString(),
                       QStringLiteral("全局相机名（需在相机管理中绑定并打开，如 Camera1）")),
        makeIntParam(QStringLiteral("lineIndex"), 0, 0, 15,
                     QStringLiteral("IO 线序号（0 基，对应 Line1..）")),
        makeEnumParam(QStringLiteral("lineMode"), 1,
                      QStringList{QStringLiteral("输入"), QStringLiteral("输出")},
                      QStringLiteral("线方向")),
        makeEnumParam(QStringLiteral("action"), 1,
                      QStringList{QStringLiteral("读"), QStringLiteral("写")},
                      QStringLiteral("动作")),
        makeBoolParam(QStringLiteral("writeValue"), false,
                      QStringLiteral("写入值（action=写 时生效）")),
    });
    setParamTooltip(QStringLiteral("cameraName"),
                    QStringLiteral("全局相机名，需在相机管理里绑定并打开（如 Camera1）"));
    setParamTooltip(QStringLiteral("lineIndex"),
                    QStringLiteral("相机 IO 线序号（从 0 开始，对应 Line1 起）"));
    setParamTooltip(QStringLiteral("lineMode"),
                    QStringLiteral("线方向：0=输入；1=输出"));
    setParamTooltip(QStringLiteral("action"),
                    QStringLiteral("动作：0=读；1=写"));
    setParamTooltip(QStringLiteral("writeValue"),
                    QStringLiteral("写入的电平值（动作选写时生效）"));
    m_params[QStringLiteral("lastError")] = QString();
    setParamDirect(QStringLiteral("moduleStatus"), false);
}

void CameraIoNode::run(bool /*autoSwitch*/)
{
    m_params[QStringLiteral("lastError")] = QString();
    setParamDirect(QStringLiteral("moduleStatus"), false);
    // 直接 run() 不走基类失败清场：先清空三路输出，失败轮不得残留上一轮「值/成功/错误」。
    clearAllOutputData();
    bool value = false;
    try {
        const QString cameraName =
            m_params.value(QStringLiteral("cameraName"), QString()).toString().trimmed();
        if (cameraName.isEmpty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("请设置相机名");
            return;
        }
        GlobalCameraManager *gcm = GlobalCameraManager::instance();
        // K 复核：fromJson/参数绑定可能绕过 setParam 直接写 m_params，执行前再同步一次
        // consumer 门闸——否则 GlobalCameraDialog 解绑时看不到消费者，拆掉在飞句柄。
        syncCameraConsumer(cameraName);

        const int lineIndex = m_params.value(QStringLiteral("lineIndex"), 0).toInt();
        const int lineMode  = m_params.value(QStringLiteral("lineMode"), 1).toInt();
        const int action    = m_params.value(QStringLiteral("action"), 1).toInt();

        // 写操作要求线方向为输出（参数级校验，与相机是否在线无关）
        if (action == 1 && lineMode == 0) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("写入操作要求线方向=输出(1)");
            return;
        }

        void *hCamera = gcm->getCameraHandle(cameraName);
        if (!hCamera) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("相机未打开或不存在");
            return;
        }

        if (action == 1) {
            // 动态写入值：若"值"输入端口已连接则优先，否则用参数
            auto inVal = getInputData(1);
            if (inVal && inVal->getType() == DataObject::DataType::Bool)
                value = inVal->getData().toBool();
            else
                value = m_params.value(QStringLiteral("writeValue"), false).toBool();
            if (!gcm->setCameraLineValue(cameraName, lineIndex, value)) {
                m_params[QStringLiteral("lastError")] = QStringLiteral("写入相机 IO 失败");
                return;
            }
        } else {
            // 读
            if (!gcm->getCameraLineValue(cameraName, lineIndex, value)) {
                m_params[QStringLiteral("lastError")] = QStringLiteral("读取相机 IO 失败");
                return;
            }
        }

        setParamDirect(QStringLiteral("moduleStatus"), true);

        // 端口0：值（Bool）
        auto valObj = QSharedPointer<DataObject>::create();
        valObj->setData(QVariant(value));
        valObj->setType(DataObject::DataType::Bool);
        setOutputData(0, valObj);

        // 端口1：成功（Bool）
        auto okObj = QSharedPointer<DataObject>::create();
        okObj->setData(QVariant(true));
        okObj->setType(DataObject::DataType::Bool);
        setOutputData(1, okObj);

        // 端口2：错误（String）
        auto errObj = QSharedPointer<DataObject>::create();
        errObj->setData(QVariant(QString()));
        errObj->setType(DataObject::DataType::String);
        setOutputData(2, errObj);
    } catch (const std::exception &e) {
        VFP_DEBUG << "CameraIoNode error:" << e.what();
        m_params[QStringLiteral("lastError")] = QString::fromLocal8Bit(e.what());
    } catch (...) {
        m_params[QStringLiteral("lastError")] = QStringLiteral("未知错误");
    }
}

QWidget *CameraIoNode::createParamPanel()
{
    return createAutoParamPanel();
}

void CameraIoNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}
