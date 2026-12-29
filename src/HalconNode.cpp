#include <QThread>
#include "FlowExecutor.h"
#include "HalconNode.h"
#include "FlowCanvasStyle.h"
#include <QBuffer>
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>
#include <QSet>
#include <QIODevice>
#include <QPointer>
#include <QScopeGuard>
#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QCompleter>
#include <QStringListModel>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QGroupBox>
#include <QElapsedTimer>
#include <QTimer>
#include <QFileDialog>
#include <QTimer>
#include <QSignalBlocker>
#include <QRegularExpression>
#include "DataObject.h"
#include "Port.h"
#include "Connection.h"
#include "FlowScene.h"
#include "AppLog.h"
#include "GlobalVariableManager.h"
#include "NodeResultFields.h"
#include "VmSharedText.h"   // U-18：原因字段的口径（作废侧与 FlowExecutor 发布侧同一个谓词）
#include "ProjectPaths.h"   // 179 行：拾取落参把方案目录内的绝对拾取换相对形态
#include <QMenu>

namespace {

/// U-18：把上一轮留下的原因字段作废（写成空 QVariant ⇒ 既不会被发布，也不会被当成输出项）。
/// 原因字段属于「本轮的结果」：本轮没人写它，它就是空的；留着上一轮的文本，面板会把
/// 旧原因当本轮原因显示（实测形态：相机断连导致缺输入图像那一轮，仍报"标定点对数不足"）。
void invalidateReasonFields(ThreadSafeParams &params)
{
    const QStringList names = params.keys();
    for (const QString &k : names) {
        if (isNodeReasonKey(k))
            params.insert(k, QVariant());
    }
}

/// OP-062：编辑期参数引用体检——把「引用了不存在的模块/全局变量」定位到具体字段。
/// 只做提示（红框 + tooltip），不阻止编辑；执行期仍由 FlowExecutor::validateParamReferencesForExecution 判红。
QStringList invalidParamReferenceReasons(const HalconNode *node, const QString &text)
{
    QStringList reasons;
    if (!node || text.isEmpty() || !text.contains(QLatin1Char('{')))
        return reasons;
    static const QRegularExpression refPattern(QStringLiteral(R"(\{([^{}]+)\})"));
    static const QRegularExpression modulePattern(QStringLiteral(R"(\A(\d+)(?:\.(.+))?\z)"));
    FlowScene *scene = node->flowSceneRef();
    auto matches = refPattern.globalMatch(text);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const QString token = match.captured(1).trimmed();
        if (token.startsWith(QStringLiteral("global."))) {
            const QString name = token.mid(7).trimmed();
            if (name.isEmpty() || !GlobalVariableManager::instance()->variableExists(name))
                reasons << QStringLiteral("全局变量「%1」不存在").arg(name);
            continue;
        }
        const QRegularExpressionMatch moduleMatch = modulePattern.match(token);
        if (!moduleMatch.hasMatch())
            continue;   // 非参数引用语法（如 {round.sequence}），不在这里判
        const int moduleId = moduleMatch.captured(1).toInt();
        if (moduleId == node->moduleId()) {
            reasons << QStringLiteral("不能引用本节点自身：%1").arg(match.captured(0));
            continue;
        }
        if (!scene)
            continue;   // 没有场景上下文（独立面板）时只查自身引用与全局变量
        bool found = false;
        for (NodeBase *n : scene->nodes()) {
            if (n && n->moduleId() == moduleId) {
                found = true;
                break;
            }
        }
        if (!found)
            reasons << QStringLiteral("模块 %1 不在当前流程里（可能已删除）").arg(moduleId);
    }
    return reasons;
}

void applyParamReferenceHint(QLineEdit *edit, const HalconNode *node)
{
    if (!edit || !node)
        return;
    const QStringList reasons = invalidParamReferenceReasons(node, edit->text());
    if (reasons.isEmpty()) {
        if (edit->property("vfpRefInvalid").toBool()) {
            edit->setStyleSheet(QString());
            edit->setToolTip(edit->property("vfpBaseTooltip").toString());
            edit->setProperty("vfpRefInvalid", false);
        }
        return;
    }
    if (!edit->property("vfpRefInvalid").toBool()) {
        edit->setProperty("vfpBaseTooltip", edit->toolTip());
        edit->setProperty("vfpRefInvalid", true);
    }
    edit->setStyleSheet(QStringLiteral("QLineEdit{border:1px solid #e05252;}"));
    edit->setToolTip(QStringLiteral("参数引用无效：%1").arg(reasons.join(QStringLiteral("；"))));
}

void attachParamReferenceHint(QLineEdit *edit, HalconNode *node)
{
    if (!edit || !node)
        return;
    QPointer<HalconNode> guard(node);
    QObject::connect(edit, &QLineEdit::textChanged, edit, [edit, guard](const QString &) {
        if (!guard)
            return;
        applyParamReferenceHint(edit, guard.data());
    });
    applyParamReferenceHint(edit, node);
}

} // namespace

HalconNode::HalconNode(QObject *parent, bool withDefaultImagePort)
    : NodeBase(parent)
{
    m_type = IMAGE_PROCESSING;
    m_withDefaultImagePort = withDefaultImagePort;

    // 初始化实时预览定时器
    m_previewTimer = new QTimer(this);
    m_previewTimer->setSingleShot(true);
    m_previewTimer->setInterval(PREVIEW_DELAY_MS);
    connect(m_previewTimer, &QTimer::timeout, this, &HalconNode::executePreview);
}

HalconNode::~HalconNode()
{
    m_previewTimer->stop();
    m_inputImage.Clear();
    m_outputImage.Clear();
}

void HalconNode::init()
{
    // HalconNode是非图像获取算子，必须有输入图像参数
    addInputPort(QStringLiteral("输入图像"));

    // B1 统一输出：所有工具只对外暴露一个「输出」端口（图像 + 结果同一对象）。
    // 子类 init() 里后续的 addOutputPort 会被折叠成具名子结果，不再长出第 2 个红点。
    if (m_withDefaultImagePort)
        addOutputPort(QStringLiteral("输出"), PortDataType::Image);

    // 初始化默认参数
    setParamDirect(QStringLiteral("moduleStatus"), false); // 模块状态（bool量）
}

Port *HalconNode::addOutputPort(const QString &name, PortDataType dataType)
{
    if (!aggregatesOutputPorts())
        return NodeBase::addOutputPort(name, dataType);

    if (!m_mainPortDeclared) {
        m_mainPortDeclared = true;
        m_declaredMainPortType = dataType;
        m_mainPortName = name;
        m_logicalOutputs.clear();
        // 聚合端口对下游一视同仁：类型给 Any，"结果"也能接到数值/布尔输入端。
        // 端口声明类型另存 m_declaredMainPortType，产出守卫按它判（不按 Any）。
        return NodeBase::addOutputPort(name, PortDataType::Any);
    }

    // 第 2..N 个输出：只登记名称/类型，数据仍写 m_outputData[i]，由 process() 合并。
    m_logicalOutputs.append(qMakePair(name, dataType));
    return m_outputPorts.value(0);
}

bool HalconNode::requiresInputImage() const
{
    // 判据取端口类型而非注册分类：分类由拖放/注册路径决定，端口类型才是节点自身的声明。
    for (Port *p : m_inputPorts) {
        if (p && p->dataType() == PortDataType::Image)
            return true;
    }
    return false;
}

bool HalconNode::requiresImageOutput() const
{
    // 与 requiresInputImage() 对称：只有"吃图并且对外承诺吐图"的节点才必须有产出。
    if (!requiresInputImage())
        return false;
    if (m_outputPorts.isEmpty())
        return false;
    // B1：端口本身是 Any（聚合），"是否承诺吐图"看首次 addOutputPort 的声明类型
    return m_declaredMainPortType == PortDataType::Image;
}

QSet<int> HalconNode::requiredInputDataPorts() const
{
    // 判据同样取端口类型：非 Image 输入端口即视为必填数据输入。
    // 该默认值只对**走 processDataOutputs() 的节点**生效（图像算子不经过这里），
    // 所以不必担心"某图像算子有个数值旁路输入"被误判成必填。
    QSet<int> required;
    for (int i = 0; i < m_inputPorts.size(); ++i) {
        Port *p = m_inputPorts.value(i);
        if (p && p->dataType() != PortDataType::Image)
            required.insert(i);
    }
    return required;
}

bool HalconNode::requiresDataOutput() const
{
    if (!aggregatesOutputPorts()) {
        for (Port *p : m_outputPorts) {
            if (p && p->dataType() != PortDataType::Image)
                return true;
        }
        return false;
    }
    // B1：真实端口是 Any，按"主端口声明类型 + 子输出类型"判是否承诺出数据
    if (m_declaredMainPortType != PortDataType::Image)
        return true;
    for (const auto &lo : m_logicalOutputs) {
        if (lo.second != PortDataType::Image)
            return true;
    }
    return false;
}

QVector<QPair<QString, ConstDataObjectPtr>> HalconNode::namedOutputs() const
{
    // S2 复核：非聚合节点（如 ConditionalNode 的 TRUE/FALSE 分支端口）有多个真实端口，
    // 原实现只取端口 0，运行界面与输出查看器都看不到其余分支。非聚合时回退到基类
    // 按全部真实端口枚举；聚合节点才走"主端口 + attachedResults"折叠口径。
    if (!aggregatesOutputPorts())
        return NodeBase::namedOutputs();
    QVector<QPair<QString, ConstDataObjectPtr>> out;
    const ConstDataObjectPtr main = getOutputData(0);
    if (!main)
        return out;
    // 主结果沿用它在原端口清单里的名字（"值"/"匹配结果"/"输出"…），
    // 运行界面按名取值（IO 状态灯消费 值/成功/错误）才能对上。
    const QString primaryName = main->primaryName().isEmpty() ? QStringLiteral("输出")
                                                             : main->primaryName();
    out.append(qMakePair(primaryName, main));
    for (const auto &att : main->attachedResults()) {
        if (att.second)
            out.append(att);
    }
    return out;
}

bool HalconNode::inputDataPresent(int portIndex) const
{
    const ConstDataObjectPtr data = getInputData(portIndex);
    if (!data)
        return false;
    // 只认"带值"的对象：setImage() 不写 m_data（见 DataObject.cpp 的注释），
    // 所以误接到数据端口上的图像对象在这里就是无值 ⇒ 不算有效输入。
    const QVariant var = data->getData();
    return var.isValid() && !var.isNull();
}

QVector<NodeResultField> HalconNode::resultDisplayFields() const
{
    // VM「模块结果」最低口径：耗时 + 模块状态。具体算子（卡尺/Blob/匹配等）有自己的
    // 结果字段表，覆写本方法；未覆写的图像处理类算子至少不再把配置参数平铺进结果表。
    QVector<NodeResultField> fields;
    fields << resultValue(QStringLiteral("elapsedMs"), QStringLiteral("耗时"),
                          QStringLiteral("ms"), 0)
           << resultStatus(QStringLiteral("moduleStatus"), QStringLiteral("模块状态"));
    // 矩形 ROI 算子补官方「检测区域」四项（值由 FlowExecutor 在每轮结果里统一回写，
    // 算子自身不必重复写 param；非矩形 ROI/无 ROI 的工具不声明这组字段）。
    if (geometryRoiType() == RoiType::Rect) {
        fields << resultValue(QStringLiteral("roiCenterX"), VmSharedText::roiCenterXLabel(),
                              QStringLiteral("px"), 2)
               << resultValue(QStringLiteral("roiCenterY"), VmSharedText::roiCenterYLabel(),
                              QStringLiteral("px"), 2)
               << resultValue(QStringLiteral("roiWidth"), QStringLiteral("检测区域宽度"),
                              QStringLiteral("px"), 2)
               << resultValue(QStringLiteral("roiHeight"), QStringLiteral("检测区域高度"),
                              QStringLiteral("px"), 2)
               << resultValue(QStringLiteral("roiAngle"), QStringLiteral("检测区域角度"),
                              QStringLiteral("°"), 3);
    }
    return fields;
}

NodeDescriptor HalconNode::descriptor() const
{
    NodeDescriptor descriptor = NodeBase::descriptor();
    descriptor.params = m_paramSpecs;
    descriptor.results = resultDisplayFields();
    descriptor.inputPortCount = m_inputPorts.size();
    // 订阅源端口可以是聚合节点的逻辑子结果（1..N），上界必须用逻辑输出数而非画布点数。
    descriptor.outputPortCount = logicalOutputPortCount();
    descriptor.inputSlotCount = m_inputSlots.size();
    descriptor.executionThread = NodeExecutionThread::WorkerThread;
    for (Port *port : m_inputPorts) {
        if (!port)
            continue;
        NodePortDescriptor item;
        item.name = port->name();
        item.type = port->dataType();
        item.direction = NodePortDescriptor::Direction::Input;
        descriptor.ports.append(item);
    }
    QSet<QString> outputNames;
    for (Port *port : m_outputPorts) {
        if (!port)
            continue;
        NodePortDescriptor item;
        item.name = port->name();
        // 聚合端口对连接器暴露 Any，但对外契约仍要带声明的图像类型；其余端口用自身类型。
        item.type = (port->name() == m_mainPortName && m_declaredMainPortType != PortDataType::Any)
                        ? m_declaredMainPortType : port->dataType();
        item.direction = NodePortDescriptor::Direction::Output;
        descriptor.ports.append(item);
        outputNames.insert(item.name);
    }
    for (const auto &logical : m_logicalOutputs) {
        if (outputNames.contains(logical.first))
            continue;   // 真实端口已描述同一输出，避免重复
        NodePortDescriptor item;
        item.name = logical.first;
        item.type = logical.second;
        item.direction = NodePortDescriptor::Direction::Output;
        descriptor.ports.append(item);
        outputNames.insert(item.name);
    }
    return descriptor;
}

void HalconNode::run(bool autoSwitch)
{
    // Default implementation - just pass through the image
    m_outputImage = m_inputImage;
}

void HalconNode::setParam(const QString &name, const QVariant &value)
{
    QVariant normalized = value;
    // OP-033：声明参数、公式表达式和订阅原文属于配置；moduleStatus/测量结果等
    // 运行期写回不推进配置版本。归一化与配置判定共用同一次声明查找，避免热路径重复扫描。
    bool isConfiguration = name == QStringLiteral("expression")
        || name.startsWith(QStringLiteral("__sub__"));

    // 数值类型统一归一化：显式范围负责钳制，未声明范围的数值仍需保证类型与有限性。
    // 程序化写入（参数面板、通讯下发、节点内部写参）不能让无效数值绕过文件载入校验。
    for (const ParamSpec &spec : m_paramSpecs) {
        if (spec.name != name)
            continue;
        normalized = normalizeParamValue(spec, value);
        isConfiguration = true;
        break;
    }
    if (isConfiguration) {
        // 始终更新正式配置。OP-033 的轮次冻结由执行器的本轮快照保证：
        // 已复制快照的后级节点不会因这里的正式表写入而改变；下一轮会重新读取。
        // 不能把执行线程内的显式 setParam 当成“结果写回”吞进局部视图，
        // 否则既有连续运行中修改参数的测试与兼容路径会永久看不到新值。
        m_params.insertConfiguration(name, normalized);
    } else {
        m_params.insert(name, normalized);
    }

    // 参数变化时触发延迟预览。执行器内的结果/状态写回不应反复启动预览：
    // 那不是用户编辑，而且会在连续运行时制造过时预览任务。
    if (m_autoPreviewEnabled && !ThreadSafeParams::hasExecutionView(m_params.core())) {
        triggerDelayedPreview();
    }
}

QVariant HalconNode::getParam(const QString &name) const
{
    return m_params.value(name);   // 参数表自带读锁
}

bool HalconNode::hasParam(const QString &name) const
{
    return m_params.contains(name);
}

void HalconNode::setParamDirect(const QString &name, const QVariant &value)
{
    bool isConfiguration = name == QStringLiteral("expression")
        || name.startsWith(QStringLiteral("__sub__"));
    for (const ParamSpec &spec : m_paramSpecs) {
        if (spec.name == name) {
            isConfiguration = true;
            break;
        }
    }
    if (isConfiguration)
        m_params.insertConfiguration(name, value);
    else
        m_params.insert(name, value);
}

int HalconNode::restoreDefaultParams()
{
    int restored = 0;
    for (const ParamSpec &spec : m_paramSpecs) {
        if (!spec.defaultValue.isValid())
            continue;
        // 直接写参数表：恢复默认属于"编辑中"的动作，不应立刻触发预览/重算；
        // 提交语义由模块编辑窗的「确定」统一负责。
        // 默认值允许写成旧 int 索引；恢复时与载入/写侧一样归一化为实际存储值，
        // 避免同一配置在“恢复默认”和重新打开工程后出现两种表示。
        const QVariant normalizedDefault = normalizeParamValue(spec, spec.defaultValue);
        if (normalizedDefault.isValid())
            m_params.insertConfiguration(spec.name, normalizedDefault);
        ++restored;
    }
    return restored;
}

void HalconNode::setAutoPreviewEnabled(bool enabled)
{
    m_autoPreviewEnabled = enabled;
    if (!enabled && m_previewTimer) {
        m_previewTimer->stop();
    }
}

void HalconNode::cancelPendingPreview()
{
    m_previewSuppressed.store(true, std::memory_order_release);
    m_previewGeneration.fetch_add(1, std::memory_order_acq_rel);
    if (QThread::currentThread() == thread()) {
        if (m_previewTimer)
            m_previewTimer->stop();
    } else {
        QPointer<HalconNode> guard(this);
        QMetaObject::invokeMethod(this, [guard]() {
            if (guard && guard->m_previewTimer)
                guard->m_previewTimer->stop();
        }, Qt::QueuedConnection);
    }
}

void HalconNode::resumePreviewForEditing()
{
    m_previewSuppressed.store(false, std::memory_order_release);
}

void HalconNode::triggerDelayedPreview()
{
    if (m_previewSuppressed.load(std::memory_order_acquire))
        return;
    const quint64 generation = m_previewGeneration.load(std::memory_order_acquire);
    // r19 P1-8：执行器会在工作线程 setParam → 这里可能在非节点线程被调；
    // QTimer 只能在它所属线程启动。跨线程就排队回节点线程再触发。
    if (QThread::currentThread() != thread()) {
        QPointer<HalconNode> guard(this);
        QMetaObject::invokeMethod(this, [guard, generation]() {
            if (!guard)
                return;
            if (generation != guard->m_previewGeneration.load(std::memory_order_acquire))
                return;   // 排队期间已取消，旧触发不得复活预览
            // 代次检查与取消之间存在窗口：取消可能刚好发生在读代次之后。再查一次抑制位。
            if (guard->m_previewSuppressed.load(std::memory_order_acquire))
                return;
            if (guard->m_previewTimer && guard->m_autoPreviewEnabled)
                guard->m_previewTimer->start();
        }, Qt::QueuedConnection);
        return;
    }
    if (generation == m_previewGeneration.load(std::memory_order_acquire)
        && m_previewTimer && m_autoPreviewEnabled) {
        m_previewTimer->start();  // 重启定时器，实现防抖
    }
}

void HalconNode::executePreview()
{
    // 取消后已投递的 timeout 事件同样不得再写结果；与排队触发同一抑制位。
    if (m_previewSuppressed.load(std::memory_order_acquire))
        return;
    // 有归属执行器时登记本地执行闸门（无执行器的独立场景/测试保持原行为）：
    // 预览持节点执行锁期间不得有轮启动，否则与 resetState 取执行锁形成 ABBA。
    FlowExecutor *previewExecutor = ownerExecutor();
    if (previewExecutor && !previewExecutor->beginLocalExecution())
        return;
    const auto localExecutionGate = qScopeGuard([previewExecutor] {
        if (previewExecutor) previewExecutor->endLocalExecution();
    });
    // r19 P1-8：执行器正在处理这个节点时，别在界面线程抢同一份输入/输出。
    // 归属块先拷贝保活，执行器换绑/析构不会使状态检查访问已释放对象。
    if (auto ctx = ownerContext(); ctx && ctx->state() == ExecutionState::Running)
        return;
    if (!m_autoPreviewEnabled) return;
    // 递归锁允许同一 GUI 线程在手动执行中再次进入；活动计数负责挡住这种事件重入。
    if (isExecutionActive())
        return;

    // stop 后旧 worker 可能仍在 run()/结果收集阶段，此时上下文已不是 Running。
    // 预览绝不能在 GUI 线程等待不可协作的第三方调用；忙则跳过本次，下次参数变更再触发。
    if (!m_executionMutex.tryLock())
        return;
    const auto executionUnlock = qScopeGuard([this] { m_executionMutex.unlock(); });

    // 记录执行时间
    QElapsedTimer timer;
    timer.start();

    bool success = false;
    try {
        // 检查是否有输入数据。端口表可能被 worker 的 propagateData() 改写，
        // 必须经访问器取得共享指针副本，不能直接遍历 QMap。
        bool hasInput = false;
        const int inputSlotCount = qMax(m_inputPorts.size(), logicalInputPortCount());
        for (int slot = 0; slot < inputSlotCount; ++slot) {
            const ConstDataObjectPtr input = getInputData(slot);
            // r19 P2：判据取反了（原写 !IsInitialized()，会把"没有图"当成有输入）
            if (input && input->getImage().IsInitialized()) {
                hasInput = true;
                break;
            }
        }

        if (hasInput || m_inputImage.IsInitialized()) {
            success = process();
            if (success) {
                displayImage();
            }
        }
    } catch (const std::exception &e) {
        VFP_DEBUG << "Preview error:" << e.what();
        success = false;
    }

    qint64 elapsed = timer.elapsed();
    emit executionTimeMeasured(this, elapsed);
    emit previewCompleted(this, success);

    VFP_DEBUG << "Auto preview for" << name() << ":" << (success ? "success" : "failed")
              << "time:" << elapsed << "ms";
}

void HalconNode::drawResult()
{
    // Default implementation - do nothing
}

QJsonObject HalconNode::toJson() const
{
    QJsonObject json;
    json["name"] = name();
    json["type"] = m_type;
    json["nodeType"] = m_type;
    json["nodeName"] = name();
    json["position"] = QJsonObject({
        {"x", m_position.x()},
        {"y", m_position.y()}
    });
    json["size"] = QJsonObject({
        {"width", m_size.width()},
        {"height", m_size.height()}
    });
    json["moduleId"] = moduleId();
    json["executionSuccess"] = m_executionSuccess.load(std::memory_order_relaxed);
    json["enabled"] = m_enabled.load(std::memory_order_relaxed);
    
    // Add parameters（运行中保存方案也安全：只取正式配置表，绝不把执行视图里的
    // 引用解析值/本轮临时值存成常量）
    QJsonObject params;
    const QMap<QString, QVariant> snapshot =
        ThreadSafeParams::snapshotFormal(m_params.core());
    for (auto it = snapshot.constBegin(); it != snapshot.constEnd(); ++it) {
        params[it.key()] = QJsonValue::fromVariant(it.value());
    }
    json["params"] = params;

    // B2 单输入契约：逻辑输入槽的订阅绑定（按模块号存盘）。
    // 放在基类 toJson 里，方案保存 / 片段复制 / 模板存盘等所有路径都自动带上。
    const QMap<int, InputBinding> bindings = inputBindings();
    if (!bindings.isEmpty()) {
        QJsonArray bindingArray;
        for (auto it = bindings.constBegin(); it != bindings.constEnd(); ++it) {
            QJsonObject bindingJson;
            bindingJson["slot"] = it.key();
            bindingJson["sourceModuleId"] = it.value().sourceModuleId;
            bindingJson["sourcePort"] = it.value().sourcePort;
            bindingArray.append(bindingJson);
        }
        json[QStringLiteral("inputBindings")] = bindingArray;
    }

    {
        QMutexLocker maskLocker(&m_maskMutex);   // 运行中存盘也不得与 UI 侧写掩膜竞争
        if (!m_editMask.isNull()) {
            QByteArray bytes;
            QBuffer buf(&bytes);
            buf.open(QIODevice::WriteOnly);
            m_editMask.save(&buf, "PNG");
            json[QStringLiteral("editMaskPng")] = QString::fromLatin1(bytes.toBase64());
        }
    }

    return json;
}

QImage HalconNode::editMask() const
{
    QMutexLocker locker(&m_maskMutex);
    return m_editMask;   // 持锁拷贝（隐式共享浅引用，不把内部状态暴露给调用方）
}

bool HalconNode::hasEditMask() const
{
    QMutexLocker locker(&m_maskMutex);
    return !m_editMask.isNull();
}

void HalconNode::setEditMask(const QImage &mask)
{
    QMutexLocker locker(&m_maskMutex);
    if (mask.isNull()) {
        m_editMask = QImage();
        return;
    }
    m_editMask = mask.convertToFormat(QImage::Format_Grayscale8);
}

void HalconNode::clearEditMask()
{
    QMutexLocker locker(&m_maskMutex);
    m_editMask = QImage();
}

void HalconNode::fromJson(const QJsonObject &json)
{
    setName(json["name"].toString());
    if (json.contains("nodeName")) {
        setName(json["nodeName"].toString());
    }
    m_type = static_cast<NodeType>(json["type"].toInt());
    if (json.contains("nodeType")) {
        m_type = static_cast<NodeType>(json["nodeType"].toInt());
    }
    
    QJsonObject posJson = json["position"].toObject();
    m_position = QPointF(posJson["x"].toDouble(), posJson["y"].toDouble());
    
    QJsonObject sizeJson = json["size"].toObject();
    qreal width = sizeJson["width"].toDouble();
    qreal height = sizeJson["height"].toDouble();
    if (width < 1.0)
        width = FlowCanvasStyle::kNodeWidth;
    if (height < 1.0)
        height = FlowCanvasStyle::kNodeHeight;
    m_size = QSizeF(qMax(width, FlowCanvasStyle::kNodeWidth),
                    qMax(height, FlowCanvasStyle::kNodeHeight));
    
    // 恢复模块ID（可选，因为模块ID是运行时生成的）
    if (json.contains("moduleId")) {
        const int storedId = json[QStringLiteral("moduleId")].toInt();
        // S2 复核：原实现直接写 m_stateBody->moduleId，绕开 setModuleId 的 id<=0
        // 防护，非法号会让订阅绑定被静默丢弃、{模块号} 引用与结果表键失效。
        // setModuleId 内部已含 reserveModuleId 与正值校验，直接复用。
        setModuleId(storedId);
    }
    
    // B2：恢复逻辑输入槽的订阅绑定（模块号此时已恢复，运行期按号解析源节点）
    {
        QMutexLocker locker(&m_bindingMutex);
        m_inputBindings.clear();
    }
    const QJsonArray bindingArray = json.value(QStringLiteral("inputBindings")).toArray();
    for (const QJsonValue &v : bindingArray) {
        const QJsonObject bindingJson = v.toObject();
        setInputBinding(bindingJson["slot"].toInt(),
                        bindingJson["sourceModuleId"].toInt(),
                        bindingJson["sourcePort"].toInt());
    }

    // 恢复执行状态
    if (json.contains("executionSuccess")) {
        m_executionSuccess = json["executionSuccess"].toBool();
    }
    if (json.contains(QStringLiteral("enabled")))
        m_enabled = json.value(QStringLiteral("enabled")).toBool(true);
    
    // Load parameters（带 schema 校验：类型/范围/枚举非法时回退默认值）
    QJsonObject paramsJson = json["params"].toObject();
    for (auto it = paramsJson.constBegin(); it != paramsJson.constEnd(); ++it) {
        const QString key = it.key();
        const ParamSpec *spec = nullptr;
        for (const ParamSpec &s : m_paramSpecs) {
            if (s.name == key) { spec = &s; break; }
        }
        if (spec) {
            const QVariant raw = it.value().toVariant();
            const QVariant fixed = normalizeParamValue(*spec, raw);
            if (fixed != raw) {
                VFP_DEBUG << "ParamSchemaFix:" << name() << key
                          << "raw=" << raw.toString() << "->" << fixed.toString();
            }
            m_params.insertConfiguration(key, fixed);
        } else {
            const QVariant value = it.value().toVariant();
            if (key == QStringLiteral("expression")
                || key.startsWith(QStringLiteral("__sub__"))) {
                m_params.insertConfiguration(key, value);
            } else {
                m_params.insert(key, value);
            }
        }
    }

    {
        QMutexLocker maskLocker(&m_maskMutex);
        m_editMask = QImage();
        const QString maskB64 = json.value(QStringLiteral("editMaskPng")).toString();
        if (!maskB64.isEmpty()) {
            const QByteArray bytes = QByteArray::fromBase64(maskB64.toLatin1());
            m_editMask.loadFromData(bytes, "PNG");
            if (!m_editMask.isNull())
                m_editMask = m_editMask.convertToFormat(QImage::Format_Grayscale8);
        }
    }
}

ImageFrame HalconNode::getInputImage() const
{
    // GUI 不得等待不可协作的 worker/SDK。锁可用时复制当前帧句柄；忙时返回
    // 最近一次已发布的输入数据对象，绝不读取正在改写的 m_inputImage。
    if (m_executionMutex.tryLock()) {
        const auto unlock = qScopeGuard([this] { m_executionMutex.unlock(); });
        return m_inputImage;
    }
    if (const ConstDataObjectPtr input = getInputData(0))
        return input->getImage();
    return ImageFrame();
}

void HalconNode::setInputImage(const ImageFrame &image)
{
    QMutexLocker executionLocker(&m_executionMutex);
    m_inputImage = image;
}

ImageFrame HalconNode::getOutputImage() const
{
    // 与输入同侧：忙时读最近一次完整输出端口快照，避免等待长推理。
    if (m_executionMutex.tryLock()) {
        const auto unlock = qScopeGuard([this] { m_executionMutex.unlock(); });
        return m_outputImage;
    }
    if (const ConstDataObjectPtr output = getOutputData(0))
        return output->getImage();
    return ImageFrame();
}

QVariantMap HalconNode::commonResultFields(qint64 elapsedMs) const
{
    QVariantMap fields = NodeBase::commonResultFields(elapsedMs);
    if (geometryRoiType() != RoiType::Rect)
        return fields;
    double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
    const RoiShape shape = geometryRoi();
    if (shape.type == RoiType::Rect) {
        const QRectF box = QRectF(shape.p1, shape.p2).normalized();
        if (box.width() > 1.0 && box.height() > 1.0) {
            cx = box.x() + box.width() * 0.5;
            cy = box.y() + box.height() * 0.5;
            w = box.width();
            h = box.height();
        }
    }
    fields.insert(QStringLiteral("roiCenterX"), cx);
    fields.insert(QStringLiteral("roiCenterY"), cy);
    fields.insert(QStringLiteral("roiWidth"), w);
    fields.insert(QStringLiteral("roiHeight"), h);
    fields.insert(QStringLiteral("roiAngle"), 0.0);
    return fields;
}

bool HalconNode::evaluateGenericResultJudgment(QString *reason) const
{
    return evaluateResultJudgment(QVariantMap(), reason);
}

void HalconNode::normalizeRuntimeParams()
{
    // setParam() 已按 ParamSpec 钳制，但仍有四条绕过路径：setParamDirect、
    // fromJson 对未注册键原样写入、参数引用解析出的空串/非数值文本、
    // 各节点直接 m_params[key] = ...。只要有一条漏过，run() 里的 .toInt()
    // 就会静默变 0 或放行超大值（除零 / 负 vector size / 巨核 / 循环爆炸）。
    // 这里在每轮算法执行前统一按声明范围收口，一次覆盖全部派生算子。
    for (const ParamSpec &spec : m_paramSpecs) {
        const QVariant cur = m_params.value(spec.name);
        if (!cur.isValid())
            continue;   // 从未写过，交给 run() 自己的默认值回退
        const QVariant normalized = normalizeParamValue(spec, cur);
        if (ThreadSafeParams::hasExecutionView(m_params.core())) {
            // 当前值可能来自本轮订阅/引用覆盖：只能写执行视图，绝不能把解析后的
            // 数值写回正式配置，否则保存工程时表达式会变成常量。
            ThreadSafeParams::setExecutionValue(m_params.core(), spec.name, normalized);
        } else {
            m_params.insert(spec.name, normalized);
        }
    }
}

void HalconNode::invalidateRoundReasonFields()
{
    invalidateReasonFields(m_params);
}

bool HalconNode::process()
{
    try {
        normalizeRuntimeParams();   // 必须在任何算法读取参数之前
        // 每轮重新计算结果：先清空上一轮输出图像，避免本轮无有效结果时
        // 仍把上一轮图像作为输出发布给下游（P1）
        m_outputImage.Clear();
        // B1：逻辑输出（m_outputData 的键）也要清——聚合后它们不在接口上，
        // 但同样是"上一轮的结果"，残留会被本轮合并进去。
        clearAllOutputData();
        setResultNg(false);   // 每轮复位「判 NG 但结果有效」，只有 run() 显式声明才保留输出
        // U-18：同一处作废上一轮的原因字段——图像侧有 P1/P2 的清场，原因字段原来没人清，
        // 于是「本轮判红但没人写原因」时面板显示的还是上一轮的原因（闸 B 实测到这一形态）。
        invalidateReasonFields(m_params);

        // 与 FlowExecutor::propagateData 对齐：连线上的图像进入 m_inputData，此处同步到 m_inputImage
        if (!m_inputPorts.isEmpty()) {
            if (m_inputData.contains(0) && m_inputData[0] && m_inputData[0]->getImage().IsInitialized()) {
                m_inputImage = m_inputData[0]->getImage();
            } else {
                m_inputImage.Clear();  // 输入变空/失效时清空旧图，避免保留上一轮图像（P2）
            }
        }

        // 声明"必须有输入图像"的节点，本轮没有可用图像 ⇒ 必须显式失败（P0-1 的另一半）。
        // 否则"成功默认值"会让 run() 里 `if (!initialized) return;` 的节点在空输入下显示绿灯。
        if (requiresInputImage() && !m_inputImage.IsInitialized()) {
            // 真实执行路径的守卫在 run() 之前：这里必须写原因，否则现场只看到红灯没原因。
            m_params[QStringLiteral("lastError")] = QStringLiteral("算子缺少输入图像");
            m_params[QStringLiteral("moduleStatus")] = false;
            clearAllOutputData();
            return false;
        }

        // 成功默认值（P0-1）：本族多数 run() 只在 catch 分支写 moduleStatus=false、成功路径
        // 从不写位，而 init() 把它初值化为 false ⇒ 这些算子被拖进流程即恒判失败。契约改为
        // "本轮 run() 未显式声明失败即视为成功"：每轮先预置 true，失败必须由 run() 显式写 false。
        m_params[QStringLiteral("moduleStatus")] = true;

        run();

        // 失败状态传播：子类 run() 在 catch 中设置 moduleStatus=false 时，
        // 此处必须如实返回失败，避免上游把失败当成功继续传播。
        // 结果判断类算子（卡尺/Blob）判 NG 时结果仍然有效：保留输出并照常发布，
        // 让画布/结果面板显示红色结果；异常或执行失败仍按原逻辑清空。
        const bool moduleOk = !(m_params.contains(QStringLiteral("moduleStatus"))
                                && !m_params[QStringLiteral("moduleStatus")].toBool());
        // VM「结果显示 → 结果判断」通用条件已上移到 NodeBase::execute() 统一应用：
        // 那里覆盖所有节点类型与所有执行路径，且能拿到本轮耗时/ROI 等公共字段。
        // 此处只保留节点自带判断（卡尺/Blob/模板）的结果，不再重复判一次。
        const bool judgedOk = moduleOk;
        if (!judgedOk && !isResultNg()) {
            m_outputImage.Clear();
            // 失败清空全部输出，避免下游误用上一轮结果（P2）
            clearAllOutputData();
            return false;
        }

        // WS-21：帧信息跟着图像走——输出图自己没带帧信息时继承输入图的（发布前写好，之后不再改）。
        if (m_outputImage.IsInitialized() && !m_outputImage.hasFrameInfo()
            && m_inputImage.hasFrameInfo()) {
            m_outputImage.setFrameInfo(m_inputImage.frameInfo());
        }
        ImageFrame output(m_outputImage);
        // B1：聚合节点还要看逻辑输出里的图（二值图/带框图/旋转图…），后写的（处理更深的）优先
        if (aggregatesOutputPorts()) {
            QMap<int, ConstDataObjectPtr> outputs;
            {
                QMutexLocker locker(&m_dataMutex);
                outputs = m_outputData;
            }
            for (auto it = outputs.constBegin(); it != outputs.constEnd(); ++it) {
                if (!it.value())
                    continue;
                const ImageFrame img = it.value()->getImage();
                if (img.IsInitialized())
                    output = img;
            }
        }

        // 成功必须有产出（S-1）：本族大量 run() 的失败/异常分支只做 `m_outputImage.Clear();
        // return;`，从不写 moduleStatus=false，而 catch(const std::exception&) 同样不清位
        // ⇒ 契约翻转后这些路径一律判成功，末端节点拿到空图而整条流程显示绿灯，中间节点则把
        // 红灯甩给下一个图像消费者（报"缺输入图像"，与真实原因不符）。凡承诺吐图的节点，
        // 没有产出就是失败，不能靠逐个节点补写位。
        if (judgedOk && requiresImageOutput() && !output.IsInitialized()) {
            m_params[QStringLiteral("moduleStatus")] = false;
            clearAllOutputData();
            return false;
        }
        // B1：承诺出数据（结果/数值）的节点，本轮一个逻辑输出都没有同样判失败
        if (judgedOk && requiresDataOutput()) {
            bool produced = false;
            {
                QMutexLocker locker(&m_dataMutex);
                for (auto it = m_outputData.constBegin(); it != m_outputData.constEnd(); ++it) {
                    if (it.value()) {
                        produced = true;
                        break;
                    }
                }
            }
            if (!produced && !output.IsInitialized()) {
                m_params[QStringLiteral("moduleStatus")] = false;
                clearAllOutputData();
                return false;
            }
        }

        if (aggregatesOutputPorts()) {
            publishAggregatedOutputs();
        } else if (output.IsInitialized()) {
            auto outObj = QSharedPointer<DataObject>::create();
            outObj->setImage(output);
            setOutputData(0, outObj);
        } else if (!m_outputPorts.isEmpty()) {
            setOutputData(0, QSharedPointer<DataObject>());
        }

        return judgedOk;
    } catch (...) {
        setResultNg(false);   // 异常不是"判 NG 但结果有效"：不得让标志残留
        m_params["moduleStatus"] = false;
        // r19 P2：现场只看到"红节点"、不知道原因——异常必须留下 lastError
        if (m_params.value(QStringLiteral("lastError")).toString().trimmed().isEmpty())
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("节点执行抛出异常（原因未提供）");
        m_outputImage.Clear();
        // 异常失败清空全部输出（P2）
        clearAllOutputData();
        return false;
    }
}

void HalconNode::clearAllOutputData()
{
    QMutexLocker locker(&m_dataMutex);
    if (aggregatesOutputPorts()) {
        m_outputData.clear();   // 逻辑端口一并清（聚合后它们不在接口上，但同属本轮结果）
        return;
    }
    for (int p = 0; p < m_outputPorts.size(); ++p)
        m_outputData.remove(p);
}

void HalconNode::publishAggregatedOutputs()
{
    QMap<int, ConstDataObjectPtr> outputs;
    {
        QMutexLocker locker(&m_dataMutex);
        outputs = m_outputData;
    }

    ImageFrame image(m_outputImage);
    ConstDataObjectPtr primary;
    int primaryKey = -1;
    QVector<QPair<int, ConstDataObjectPtr>> extras;

    for (auto it = outputs.constBegin(); it != outputs.constEnd(); ++it) {
        const ConstDataObjectPtr &obj = it.value();
        if (!obj)
            continue;
        const ImageFrame img = obj->getImage();
        if (img.IsInitialized())
            image = img;         // 后写的（处理更深的）图像优先
        // 纯图像对象只贡献图像；带主值/测量结果的对象（含透传的聚合对象）进主结果候选
        const bool pureImage = obj->getType() == DataObject::DataType::Image
                               && !obj->hasMeasureResult() && !obj->primaryValue().isValid();
        if (pureImage)
            continue;
        if (!primary) {
            primary = obj;
            primaryKey = it.key();
        } else {
            extras.append(qMakePair(it.key(), obj));
        }
    }

    auto merged = QSharedPointer<DataObject>::create();
    if (image.IsInitialized())
        merged->setImage(image);

    if (primary) {
        // 历史 XLD/Region 图标字段已随 HALCON 退役（ADR-20261223）；
        // 主结果仍保留类型/主值/测量结果与具名子结果。
        // 主结果：保留原类型/原值 —— 老的 getData()/getType() 读取者行为不变
        merged->setData(primary->getData());
        merged->setType(primary->getType());
        // 主结果是 Measure 时可携带多路结果：全部并入（只搬第一路会丢剩余结果）。
        // 非 Measure 主结果维持原语义（getData/type 不被附加结果改写）。
        if (primary->getType() == DataObject::DataType::Measure) {
            for (const MeasureResult &r : primary->measureResults())
                merged->attachMeasureResult(r);
        }
        // 透传节点（延时等）带进来的具名子结果要原样保留
        for (const auto &att : primary->attachedResults())
            merged->attachResult(att.first, att.second);
        merged->setPrimaryName(primaryKey == 0
                                   ? m_mainPortName
                                   : (primaryKey - 1 < m_logicalOutputs.size()
                                          ? m_logicalOutputs.at(primaryKey - 1).first
                                          : m_mainPortName));
    } else {
        merged->setPrimaryName(m_mainPortName);
    }

    // 其它逻辑输出：测量结果并进结果表（叠加层要全部画出来），其余按端口名存为子结果
    for (const auto &e : extras) {
        const ConstDataObjectPtr &obj = e.second;
        if (!obj)
            continue;
        if (obj->hasMeasureResult()) {
            // 多路结果（如 Blob 的每个检测框）逐条并入：叠加层/结果表要全部可读
            for (const MeasureResult &r : obj->measureResults())
                merged->attachMeasureResult(r);
        }
        const int logical = e.first;
        const QString name = (logical > 0 && logical - 1 < m_logicalOutputs.size())
                                 ? m_logicalOutputs.at(logical - 1).first
                                 : QStringLiteral("输出%1").arg(logical + 1);
        merged->attachResult(name, obj);
    }

    if (!primary && !image.IsInitialized()) {
        setOutputData(0, QSharedPointer<DataObject>());
        return;
    }

    // 逻辑子输出仍留在各自的旧键上（getOutputData(1..N) 的老读取者——用例/脚本/旧插件——
    // 行为不变）；接口上只有端口 0 这一个红点。
    setOutputData(0, merged);
}

bool HalconNode::processDataOutputs()
{
    normalizeRuntimeParams();   // 与 process() 同一道运行时参数防线
    // 数据型孪生路径同样要每轮复位，否则上一轮 NG 会跨轮残留（P0 状态位契约）
    setResultNg(false);
    const auto clearAllOutputs = [this] {
        clearAllOutputData();
    };
    const auto failRound = [this, &clearAllOutputs] {
        setResultNg(false);
        m_params[QStringLiteral("moduleStatus")] = false;
        clearAllOutputs();
        return false;
    };
    // S-2（第五轮审核）：本函数修掉的是"静默成功"，但三条失败路径在日志里长得一模一样
    // 就等于留下"静默失败"——现场只能靠猜。每条各留一行带节点名与原因的诊断。
    const auto portLabel = [this](int idx) -> QString {
        const QList<Port *> ports = inputPorts();
        if (idx < 0 || idx >= ports.size() || !ports.at(idx)) {
            return QStringLiteral("port#%1").arg(idx);
        }
        return QStringLiteral("%1(port#%2)").arg(ports.at(idx)->name()).arg(idx);
    };

    try {
        // 本族节点不产图：先清掉图像与上一轮输出，"本轮没有产出"必须表现为端口为空，
        // 而不是残留上一轮的值（process() 里 P1/P2 两条注释的数据侧对应）
        m_outputImage.Clear();
        clearAllOutputs();
        invalidateReasonFields(m_params);   // U-18：原因字段同属"本轮结果"，与端口一起作废

        // 空载守卫：必填数据端口没有可用值 ⇒ 不得成功。
        // 少了这一条，"分类恒为'中'、筛选恒为 false、格式化恒为模板"都会以绿灯传给下游。
        const QSet<int> required = requiredInputDataPorts();
        QStringList missingPorts;
        for (int idx : required) {
            if (!inputDataPresent(idx)) {
                missingPorts << portLabel(idx);
            }
        }
        if (!missingPorts.isEmpty()) {
            missingPorts.sort();
            VFP_DEBUG << "数据型节点失败[必填端口无值]" << name() << missingPorts.join(QStringLiteral(", "));
            return failRound();
        }

        // 成功默认值（P0-1 同一条契约）：本族 run() 从不写 moduleStatus，失败只能靠
        // 显式写位或下面的产出守卫，所以每轮先预置 true。
        m_params[QStringLiteral("moduleStatus")] = true;

        run();

        if (!m_params[QStringLiteral("moduleStatus")].toBool()) {
            VFP_DEBUG << "数据型节点失败[run() 显式置否]" << name();
            return failRound();
        }

        // 产出守卫（S-1 的数据侧孪生）：承诺出数据的节点，本轮全部逻辑输出为空就是失败
        if (requiresDataOutput()) {
            bool produced = false;
            {
                QMutexLocker locker(&m_dataMutex);
                for (auto it = m_outputData.constBegin(); it != m_outputData.constEnd(); ++it) {
                    if (it.value()) {
                        produced = true;
                        break;
                    }
                }
            }
            if (!produced) {
                VFP_DEBUG << "数据型节点失败[承诺出数据但全部输出端口为空]" << name();
                return failRound();
            }
        }

        // B1：数据也走唯一「输出」端口（多输出同样折叠）
        publishAggregatedOutputs();
        return true;
    } catch (...) {
        setResultNg(false);   // 异常不是"判 NG 但结果有效"
        VFP_DEBUG << "数据型节点失败[抛出异常]" << name();
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
        clearAllOutputs();
        return false;
    }
}

QWidget *HalconNode::createParamPanel()
{
    // 声明式参数系统：注册了 ParamSpec 的算子自动生成参数面板
    if (!m_paramSpecs.isEmpty())
        return createAutoParamPanel();

    try {
        // Default implementation - create a panel with input image parameter
        QWidget *panel = new QWidget();
        QVBoxLayout *layout = new QVBoxLayout(panel);
        
        // 输入图像选择（非图像获取算子必须有输入图像参数）
        QLabel *inputImageLabel = new QLabel("输入图像:");
        QComboBox *inputImageCombo = new QComboBox();
        inputImageCombo->setObjectName("inputImageCombo");
        
        // Add a default label
        QLabel *label = new QLabel(QStringLiteral("该算子没有额外参数。"));
        
        // AH8c：三参数 connect 无 context，守卫必须前置才能覆盖这条 lambda。
        QPointer<HalconNode> selfGuard(this);

        // 连接输入图像选择信号
        connect(inputImageCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), panel, [=](int index) {
            if (!selfGuard) return;
            QVariant data = inputImageCombo->itemData(index);
            if (data.canConvert<QPair<NodeBase*, int>>()) {
                QPair<NodeBase*, int> pair = data.value<QPair<NodeBase*, int>>();
                NodeBase *sourceNode = pair.first;
                int portIndex = pair.second;
                
                // 这里可以保存选择的输入图像来源
                m_params["inputImageSource"] = QVariant::fromValue(QPair<NodeBase*, int>(sourceNode, portIndex));
                VFP_DEBUG << "Selected input image source:" << sourceNode->name() << "port" << portIndex;
            }
        });
        
        layout->addWidget(inputImageLabel);
        layout->addWidget(inputImageCombo);
        layout->addWidget(label);
        
        // 延迟初始化输入图像下拉菜单，确保能获取到场景
        // 上下文对象=inputImageCombo：面板销毁时这条待定定时器必须一起取消（推进计划 §3.26 U-20）
        QTimer::singleShot(100, inputImageCombo, [=]() {   // AH8c：selfGuard 已前置
            if (!selfGuard) {
                return;              // 节点已亡：这次延迟初始化不再有意义
            }
            // 保存当前选择
            int currentIndex = inputImageCombo->currentIndex();
            QVariant currentData = inputImageCombo->itemData(currentIndex);
            
            // 清空现有选项
            inputImageCombo->clear();
            // 添加默认选项
            inputImageCombo->addItem("连接到输入端口", QVariant());
            
            // 尝试获取当前场景
            FlowScene *scene = nullptr;
            
            // 方法1: 通过节点的父对象查找
            QObject *parentObj = this->parent();
            while (parentObj) {
                scene = qobject_cast<FlowScene*>(parentObj);
                if (scene) {
                    break;
                }
                parentObj = parentObj->parent();
            }
            
            // 方法2: 如果方法1失败，尝试通过面板的父控件查找
            if (!scene) {
                QWidget *parentWidget = panel->parentWidget();
                while (parentWidget) {
                    scene = qobject_cast<FlowScene*>(parentWidget);
                    if (scene) {
                        break;
                    }
                    parentWidget = parentWidget->parentWidget();
                }
            }
            
            // 如果找到了场景，枚举所有可连接的输出参数
            if (scene) {
                VFP_DEBUG << "Found scene, nodes count:" << scene->nodes().size();
                
                // 检查是否有箭头连接到当前节点
                bool hasConnection = false;
                QList<MyProject::Connection*> connectionsList = scene->connections();
                for (int i = 0; i < connectionsList.size(); ++i) {
                    MyProject::Connection *connection = connectionsList[i];
                    if (connection->targetPort() && connection->targetPort()->node() == this) {
                        hasConnection = true;
                        break;
                    }
                }

                // 只有当有箭头连接时，才枚举其他节点的输出参数
                if (hasConnection) {
                    QList<NodeBase*> nodes = scene->nodes();
                    for (int i = 0; i < nodes.size(); ++i) {
                        NodeBase *node = nodes[i];
                        // 跳过当前节点
                        if (node == this) {
                            continue;
                        }
                        
                        VFP_DEBUG << "Checking node:" << node->name() << "hasExecuted:" << node->hasExecuted();
                        
                        // 检查节点是否已经执行过
                        if (node->hasExecuted()) {
                            // 枚举节点的所有输出端口
                            for (int i = 0; i < node->outputPorts().size(); ++i) {
                                Port *outputPort = node->outputPorts()[i];
                                ConstDataObjectPtr outputData = node->getOutputData(i);
                                
                                VFP_DEBUG << "  Port:" << outputPort->name() << "outputData:" << (outputData ? "valid" : "null");
                                
                                // 检查输出数据是否存在
                                if (outputData) {
                                    // 将枚举类型转换为整数输出
                                    VFP_DEBUG << "  Data type:" << static_cast<int>(outputData->getType());
                                    // 检查输出对象是否带图像（B1：聚合端口的主类型可能是 Measure/Number）
                                    if (outputData->getImage().IsInitialized()) {
                                        QString itemText = QString("%1 [%2] - %3").arg(node->name()).arg(node->moduleId()).arg(outputPort->name());
                                        inputImageCombo->addItem(itemText, QVariant::fromValue(QPair<NodeBase*, int>(node, i)));
                                        VFP_DEBUG << "  Added item:" << itemText;
                                    }
                                }
                            }
                        }
                    }
                } else {
                    VFP_DEBUG << "No connections to current node, skipping output parameter enumeration";
                }
            } else {
                VFP_DEBUG << "Scene not found";
            }
            
            // 恢复之前的选择
            if (currentData.isValid()) {
                for (int i = 0; i < inputImageCombo->count(); ++i) {
                    QVariant data = inputImageCombo->itemData(i);
                    if (data == currentData) {
                        inputImageCombo->setCurrentIndex(i);
                        break;
                    }
                }
            }
            
            // 或者从参数中恢复选择
            if (inputImageCombo->currentIndex() == 0 && m_params.contains("inputImageSource")) {
                QVariant sourceData = m_params["inputImageSource"];
                if (sourceData.canConvert<QPair<NodeBase*, int>>()) {
                    QPair<NodeBase*, int> pair = sourceData.value<QPair<NodeBase*, int>>();
                    NodeBase *sourceNode = pair.first;
                    int portIndex = pair.second;
                    
                    for (int i = 0; i < inputImageCombo->count(); ++i) {
                        QVariant data = inputImageCombo->itemData(i);
                        if (data.canConvert<QPair<NodeBase*, int>>()) {
                            QPair<NodeBase*, int> comboPair = data.value<QPair<NodeBase*, int>>();
                            if (comboPair.first == sourceNode && comboPair.second == portIndex) {
                                inputImageCombo->setCurrentIndex(i);
                                break;
                            }
                        }
                    }
                }
            }
        });
        
        return panel;
    } catch (const std::exception &e) {
        VFP_DEBUG << "Exception in createParamPanel:" << e.what();
        return new QWidget();
    } catch (...) {
        VFP_DEBUG << "Unknown exception in createParamPanel";
        return new QWidget();
    }
}

void HalconNode::updateParamPanel(QWidget *panel)
{
    // 声明式参数系统：自动刷新
    if (!m_paramSpecs.isEmpty()) {
        updateAutoParamPanel(panel);
        return;
    }
    // Default implementation - do nothing
    if (!panel) return;
}

void HalconNode::displayImage()
{
    // Default implementation - do nothing
    ConstDataObjectPtr outputData = getOutputData(0);
    if (outputData) {
        ImageFrame image = outputData->getImage();
        if (image.IsInitialized()) {
            // 这里可以添加默认的图像显示逻辑
            VFP_DEBUG << "Displaying image from HalconNode";
        }
    }
}

// ==================== 声明式参数系统 ====================

void HalconNode::registerParam(const ParamSpec &spec)
{
    for (int i = 0; i < m_paramSpecs.size(); ++i) {
        if (m_paramSpecs[i].name == spec.name) {
            m_paramSpecs[i] = spec;
            if (!m_params.contains(spec.name)) {
                const QVariant normalized = normalizeParamValue(spec, spec.defaultValue);
                if (normalized.isValid())
                    m_params[spec.name] = normalized;
            }
            return;
        }
    }

    m_paramSpecs.append(spec);
    // 默认值本身也必须过同一描述校验；不能把非有限数或非法枚举静默种进参数表。
    if (!m_params.contains(spec.name) && spec.defaultValue.isValid()) {
        const QVariant normalized = normalizeParamValue(spec, spec.defaultValue);
        if (normalized.isValid())
            m_params[spec.name] = normalized;
    }
}

void HalconNode::registerParams(const ParamSpecList &specs)
{
    for (const auto &s : specs)
        registerParam(s);
}

QStringList HalconNode::paramCandidates(const QString & /*name*/) const
{
    return {};
}

void HalconNode::attachParamCandidates(QLineEdit *edit, const QString &paramName) const
{
    if (!edit)
        return;
    const QStringList candidates = paramCandidates(paramName);
    QCompleter *completer = edit->completer();
    if (!completer) {
        if (candidates.isEmpty())
            return;   // 没有候选就不挂空补全器，避免把普通输入框变成"必须从列表选"
        auto *model = new QStringListModel(candidates, edit);
        completer = new QCompleter(model, edit);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setFilterMode(Qt::MatchContains);
        edit->setCompleter(completer);
        return;
    }
    if (auto *model = qobject_cast<QStringListModel *>(completer->model())) {
        model->setStringList(candidates);
    } else {
        completer->setModel(new QStringListModel(candidates, completer));
    }
}

void HalconNode::setParamTooltip(const QString &name, const QString &tooltip)
{
    for (ParamSpec &spec : m_paramSpecs) {
        if (spec.name == name) {
            spec.tooltip = tooltip;
            return;
        }
    }
}

/// 列表型参数的自动面板编辑器文本：紧凑 JSON 数组（与 paramDisplayText 同口径）。
static QString paramListEditorText(const QVariant &value)
{
    const QVariantList list = isVariantListValue(value) ? variantListValue(value)
                                                        : QVariantList();
    return QString::fromUtf8(QJsonDocument(QJsonArray::fromVariantList(list))
                                 .toJson(QJsonDocument::Compact));
}

/// 只接受 JSON 数组；解析失败/顶层不是数组时不改参数表（用户还没编辑完）。
static bool parseParamListEditorText(const QString &text, QVariantList *out)
{
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isArray())
        return false;
    if (out)
        *out = doc.array().toVariantList();
    return true;
}

static QWidget *makeParamEditor(const ParamSpec &spec, QVariant &outInit)
{
    switch (spec.type) {
    case ParamType::Int: {
        auto *w = new QSpinBox();
        if (spec.hasRange) {
            w->setRange(spec.minValue.toInt(), spec.maxValue.toInt());
        } else {
            w->setRange(-2147483647, 2147483647);
        }
        if (!spec.unit.isEmpty()) w->setSuffix(QStringLiteral(" %1").arg(spec.unit));
        if (!spec.tooltip.isEmpty()) w->setToolTip(spec.tooltip);
        outInit = spec.defaultValue.toInt();
        return w;
    }
    case ParamType::Double: {
        auto *w = new QDoubleSpinBox();
        if (spec.hasRange) {
            w->setRange(spec.minValue.toDouble(), spec.maxValue.toDouble());
        } else {
            w->setRange(-1e12, 1e12);
        }
        w->setDecimals(4);
        if (!spec.unit.isEmpty()) w->setSuffix(QStringLiteral(" %1").arg(spec.unit));
        if (!spec.tooltip.isEmpty()) w->setToolTip(spec.tooltip);
        outInit = spec.defaultValue.toDouble();
        return w;
    }
    case ParamType::Bool: {
        auto *w = new QCheckBox();
        if (!spec.tooltip.isEmpty())
            w->setToolTip(spec.tooltip);
        else if (!spec.label.isEmpty())
            w->setToolTip(spec.label);
        if (!spec.label.isEmpty())
            w->setAccessibleName(spec.label);
        outInit = spec.defaultValue.toBool();
        return w;
    }
    case ParamType::String: {
        // 容器：输入框 + 参数引用按钮。按钮写「引用」，避免 32px 宽把「{}」裁成看起来像 0。
        auto *container = new QWidget();
        auto *lay = new QHBoxLayout(container);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(2);
        auto *w = new QLineEdit();
        w->setText(spec.defaultValue.toString());
        w->setObjectName(spec.name);
        w->setMinimumWidth(150);
        if (!spec.tooltip.isEmpty()) w->setToolTip(spec.tooltip);
        auto *btn = new QPushButton(QStringLiteral("引用"));
        btn->setFixedWidth(44);
        btn->setStyleSheet(QStringLiteral("padding:1px 4px;"));
        btn->setToolTip(QStringLiteral("插入参数引用：{模块号.参数} 或 {global.全局变量}"));
        btn->setProperty("_refParamName", spec.name);
        lay->addWidget(w, 1);
        lay->addWidget(btn);
        outInit = spec.defaultValue.toString();
        return container;
    }
    case ParamType::MultiLine: {
        auto *w = new QPlainTextEdit();
        w->setPlainText(spec.defaultValue.toString());
        w->setMaximumHeight(120);
        outInit = spec.defaultValue.toString();
        return w;
    }
    case ParamType::VariantList: {
        auto *w = new QPlainTextEdit();
        w->setPlainText(paramListEditorText(spec.defaultValue));
        w->setMaximumHeight(120);
        w->setToolTip(spec.tooltip.isEmpty()
                          ? QStringLiteral("JSON 数组；非法文本不会写入参数表")
                          : spec.tooltip);
        outInit = spec.defaultValue;
        return w;
    }
    case ParamType::Enum: {
        auto *w = new QComboBox();
        for (int i = 0; i < spec.enumValues.size(); ++i) {
            w->addItem(spec.enumValues.at(i),
                       enumUsesExplicitData(spec) ? spec.enumData.at(i) : QVariant(i));
        }
        w->setMinimumWidth(176);
        if (!spec.tooltip.isEmpty())
            w->setToolTip(spec.tooltip);
        else if (w->count() > 0)
            w->setToolTip(w->itemText(qBound(0, enumIndexForValue(spec, spec.defaultValue),
                                             w->count() - 1)));
        outInit = enumValueAtIndex(spec, enumIndexForValue(spec, spec.defaultValue));
        return w;
    }
    case ParamType::FilePath: {
        auto *container = new QWidget();
        auto *lay = new QHBoxLayout(container);
        lay->setContentsMargins(0, 0, 0, 0);
        auto *edit = new QLineEdit(spec.defaultValue.toString());
        auto *btn = new QPushButton(QStringLiteral("..."));
        btn->setFixedWidth(32);
        lay->addWidget(edit, 1);
        lay->addWidget(btn);
        edit->setProperty("_paramEditor", true);
        edit->setObjectName(spec.name);
        // 浏览按钮存为子属性，供连接逻辑使用
        btn->setProperty("_fileParamName", spec.name);
        outInit = spec.defaultValue.toString();
        return container;
    }
    case ParamType::Point: {
        auto *container = new QWidget();
        auto *lay = new QHBoxLayout(container);
        lay->setContentsMargins(0, 0, 0, 0);
        auto *x = new QDoubleSpinBox();
        x->setRange(-1e7, 1e7); x->setDecimals(4);
        auto *y = new QDoubleSpinBox();
        y->setRange(-1e7, 1e7); y->setDecimals(4);
        lay->addWidget(x, 1);
        lay->addWidget(y, 1);
        x->setObjectName(spec.name + QStringLiteral("_x"));
        y->setObjectName(spec.name + QStringLiteral("_y"));
        outInit = spec.defaultValue;
        return container;
    }
    case ParamType::Rect: {
        auto *container = new QWidget();
        auto *lay = new QHBoxLayout(container);
        lay->setContentsMargins(0, 0, 0, 0);
        QStringList suffix = {QStringLiteral("_x"), QStringLiteral("_y"),
                              QStringLiteral("_w"), QStringLiteral("_h")};
        for (const auto &s : suffix) {
            auto *sb = new QDoubleSpinBox();
            sb->setRange(-1e7, 1e7); sb->setDecimals(4);
            sb->setObjectName(spec.name + s);
            lay->addWidget(sb, 1);
        }
        outInit = spec.defaultValue;
        return container;
    }
    }
    auto *w = new QLineEdit();
    outInit = spec.defaultValue;
    return w;
}

QWidget *HalconNode::createAutoParamPanel()
{
    auto *panel = new QWidget();
    auto *mainLayout = new QVBoxLayout(panel);
    mainLayout->setContentsMargins(6, 6, 6, 6);
    mainLayout->setSpacing(4);

    // 按 group 分组
    QStringList groups;
    QMap<QString, QList<const ParamSpec *>> byGroup;
    for (const auto &spec : m_paramSpecs) {
        QString g = spec.group;
        if (g.isEmpty()) g = QStringLiteral("\u53C2\u6570");
        if (!byGroup.contains(g)) groups.append(g);
        byGroup[g].append(&spec);
    }
    if (groups.isEmpty()) groups.append(QStringLiteral("\u53C2\u6570"));

    for (const auto &g : groups) {
        auto *groupBox = new QGroupBox(g);
        auto *form = new QFormLayout(groupBox);
        form->setContentsMargins(8, 10, 8, 8);
        form->setHorizontalSpacing(10);
        form->setVerticalSpacing(6);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

        for (const ParamSpec *specPtr : byGroup[g]) {
            const ParamSpec &spec = *specPtr;
            QVariant initVal;
            QWidget *editor = makeParamEditor(spec, initVal);

            // 覆盖 objectName 为参数名，便于 updateAutoParamPanel 查找
            if (spec.type == ParamType::Point || spec.type == ParamType::Rect
                || spec.type == ParamType::FilePath) {
                // 复合控件：子控件已有 objectName，无需覆盖
            } else {
                editor->setObjectName(spec.name);
            }

            // 动态候选只用于补全提示：没有候选时保持普通输入框，不把候选变成合法值白名单。
            if (spec.type == ParamType::String || spec.type == ParamType::FilePath) {
                QLineEdit *lineEdit = qobject_cast<QLineEdit *>(editor);
                if (!lineEdit)
                    lineEdit = editor->findChild<QLineEdit *>(spec.name);
                if (spec.type == ParamType::String)
                    attachParamCandidates(lineEdit, spec.name);
                attachParamReferenceHint(lineEdit, this);
            }

            QString labelText = spec.label.isEmpty() ? spec.name : spec.label;
            // 单位只放在数值框后缀，避免「方格边长 (mm)」和「10.0000 mm」重复出现。
            auto *label = new QLabel(labelText);
            label->setWordWrap(true);
            label->setToolTip(spec.tooltip.isEmpty() ? labelText : spec.tooltip);
            form->addRow(label, editor);

            // 恢复当前参数值
            QVariant cur = m_params.value(spec.name, initVal);

            switch (spec.type) {
            case ParamType::Int:
                if (auto *w = qobject_cast<QSpinBox *>(editor)) {
                    QSignalBlocker b(w);
                    w->setValue(cur.toInt());
                }
                break;
            case ParamType::Double:
                if (auto *w = qobject_cast<QDoubleSpinBox *>(editor)) {
                    QSignalBlocker b(w);
                    w->setValue(cur.toDouble());
                }
                break;
            case ParamType::Bool:
                if (auto *w = qobject_cast<QCheckBox *>(editor)) {
                    QSignalBlocker b(w);
                    w->setChecked(cur.toBool());
                }
                break;
            case ParamType::String:
            case ParamType::FilePath:
                if (auto *w = qobject_cast<QLineEdit *>(editor)) {
                    QSignalBlocker b(w);
                    w->setText(cur.toString());
                    w->setCursorPosition(0);
                    if (w->toolTip().isEmpty())
                        w->setToolTip(cur.toString());
                } else {
                    // FilePath / 带引用按钮的字符串复合控件
                    auto *ed = editor->findChild<QLineEdit *>(spec.name);
                    if (ed) {
                        QSignalBlocker b(ed);
                        ed->setText(cur.toString());
                        ed->setCursorPosition(0);
                        if (ed->toolTip().isEmpty())
                            ed->setToolTip(cur.toString());
                    }
                }
                break;
            case ParamType::MultiLine:
                if (auto *w = qobject_cast<QPlainTextEdit *>(editor)) {
                    QSignalBlocker b(w);
                    w->setPlainText(cur.toString());
                }
                break;
            case ParamType::VariantList:
                if (auto *w = qobject_cast<QPlainTextEdit *>(editor)) {
                    QSignalBlocker b(w);
                    w->setPlainText(paramListEditorText(cur));
                }
                break;
            case ParamType::Enum:
                if (auto *w = qobject_cast<QComboBox *>(editor)) {
                    QSignalBlocker b(w);
                    w->setCurrentIndex(qBound(0, enumDisplayIndexForValue(spec, cur), w->count() - 1));
                    if (spec.tooltip.isEmpty())
                        w->setToolTip(w->currentText());
                }
                break;
            case ParamType::Point: {
                auto *x = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_x"));
                auto *y = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_y"));
                QPointF p = cur.toPointF();
                if (x) { QSignalBlocker b(x); x->setValue(p.x()); }
                if (y) { QSignalBlocker b(y); y->setValue(p.y()); }
                break;
            }
            case ParamType::Rect: {
                QRectF r = cur.toRectF();
                auto *x = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_x"));
                auto *y = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_y"));
                auto *w2 = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_w"));
                auto *h = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_h"));
                if (x) { QSignalBlocker b(x); x->setValue(r.x()); }
                if (y) { QSignalBlocker b(y); y->setValue(r.y()); }
                if (w2) { QSignalBlocker b(w2); w2->setValue(r.width()); }
                if (h) { QSignalBlocker b(h); h->setValue(r.height()); }
                break;
            }
            }

            // 连接信号 → setParam
            switch (spec.type) {
            case ParamType::Int:
                if (auto *w = qobject_cast<QSpinBox *>(editor)) {
                    connect(w, qOverload<int>(&QSpinBox::valueChanged), this,
                            [this, spec](int v) { setParam(spec.name, v); });
                }
                break;
            case ParamType::Double:
                if (auto *w = qobject_cast<QDoubleSpinBox *>(editor)) {
                    connect(w, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
                            [this, spec](double v) { setParam(spec.name, v); });
                }
                break;
            case ParamType::Bool:
                if (auto *w = qobject_cast<QCheckBox *>(editor)) {
                    connect(w, &QCheckBox::toggled, this,
                            [this, spec](bool v) { setParam(spec.name, v); });
                }
                break;
            case ParamType::String: {
                // 输入框（容器内）
                QLineEdit *w = nullptr;
                if (auto *direct = qobject_cast<QLineEdit *>(editor)) {
                    w = direct;
                } else {
                    w = editor->findChild<QLineEdit *>(spec.name);
                }
                if (w) {
                    connect(w, &QLineEdit::textChanged, this,
                            [this, spec](const QString &v) { setParam(spec.name, v); });
                }
                // 参数引用按钮：弹出 全局变量 + 模块输出参数 菜单
                for (QPushButton *btn : editor->findChildren<QPushButton *>()) {
                    if (btn->property("_refParamName").toString() != spec.name)
                        continue;
                    connect(btn, &QPushButton::clicked, this, [this, w]() {
                        QMenu menu;
                        auto *gvm = GlobalVariableManager::instance();
                        QMenu *gMenu = menu.addMenu(QStringLiteral("全局变量"));
                        const auto vars = gvm->variables();
                        if (vars.isEmpty()) {
                            gMenu->addAction(QStringLiteral("（无全局变量，请在系统菜单→全局变量中添加）"))
                                  ->setEnabled(false);
                        }
                        for (auto it = vars.constBegin(); it != vars.constEnd(); ++it) {
                            QAction *act = gMenu->addAction(it.key());
                            connect(act, &QAction::triggered, this, [w, key = it.key()]() {
                                if (w)
                                    w->insert(QStringLiteral("{global.%1}").arg(key));
                            });
                        }
                        QMenu *mMenu = menu.addMenu(QStringLiteral("模块输出参数"));
                        if (FlowScene *scene = this->flowSceneRef()) {
                            const auto nodes = scene->nodes();
                            for (NodeBase *n : nodes) {
                                if (n == this) continue;
                                QMenu *sub =
                                    mMenu->addMenu(QStringLiteral("%1（模块%2）")
                                                       .arg(n->name())
                                                       .arg(n->moduleId()));
                                QAction *vAct =
                                    sub->addAction(QStringLiteral("主测量值"));
                                connect(vAct, &QAction::triggered, this, [w, n]() {
                                    if (w)
                                        w->insert(
                                            QStringLiteral("{%1}").arg(n->moduleId()));
                                });
                                const auto keys = n->getAllParamNames();
                                for (const QString &k : keys) {
                                    QAction *act = sub->addAction(k);
                                    connect(act, &QAction::triggered, this,
                                            [w, n, k]() {
                                        if (w)
                                            w->insert(QStringLiteral("{%1.%2}")
                                                          .arg(n->moduleId())
                                                          .arg(k));
                                    });
                                }
                            }
                        }
                        menu.exec(QCursor::pos());
                    });
                    break;
                }
                break;
            }
            case ParamType::MultiLine:
                if (auto *w = qobject_cast<QPlainTextEdit *>(editor)) {
                    connect(w, &QPlainTextEdit::textChanged, this, [this, spec, w]() {
                        setParam(spec.name, w->toPlainText());
                    });
                }
                break;
            case ParamType::VariantList:
                if (auto *w = qobject_cast<QPlainTextEdit *>(editor)) {
                    connect(w, &QPlainTextEdit::textChanged, this, [this, spec, w]() {
                        QVariantList list;
                        if (parseParamListEditorText(w->toPlainText(), &list))
                            setParam(spec.name, list);
                    });
                }
                break;
            case ParamType::Enum:
                if (auto *w = qobject_cast<QComboBox *>(editor)) {
                    connect(w, qOverload<int>(&QComboBox::currentIndexChanged), this,
                            [this, spec, w](int idx) { setParam(spec.name, w->itemData(idx)); });
                }
                break;
            case ParamType::FilePath: {
                auto *ed = editor->findChild<QLineEdit *>(spec.name);
                auto *btn = editor->findChild<QPushButton *>();
                if (ed) {
                    connect(ed, &QLineEdit::textChanged, this,
                            [this, spec](const QString &v) { setParam(spec.name, v); });
                }
                if (btn) {
                    connect(btn, &QPushButton::clicked, this, [this, spec, ed]() {
                        QString path = QFileDialog::getOpenFileName(
                            nullptr, spec.label, ed ? ed->text() : QString());
                        if (!path.isEmpty()) {
                            /// 179 行：新方案默认方案内相对——方案目录内的拾取换相对形态，
                            /// 目录外原样（存量方案的绝对路径照旧携带，既有现场不动）。
                            path = ProjectPaths::makeSchemeRelativeIfInside(
                                ProjectPaths::currentSchemeFilePath(), path);
                            if (ed) ed->setText(path);
                            setParam(spec.name, path);
                        }
                    });
                }
                break;
            }
            case ParamType::Point: {
                auto *x = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_x"));
                auto *y = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_y"));
                if (x && y) {
                    auto update = [this, spec, x, y]() {
                        setParam(spec.name, QVariant(QPointF(x->value(), y->value())));
                    };
                    connect(x, qOverload<double>(&QDoubleSpinBox::valueChanged), this, update);
                    connect(y, qOverload<double>(&QDoubleSpinBox::valueChanged), this, update);
                }
                break;
            }
            case ParamType::Rect: {
                auto *x = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_x"));
                auto *y = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_y"));
                auto *w2 = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_w"));
                auto *h = editor->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_h"));
                if (x && y && w2 && h) {
                    auto update = [this, spec, x, y, w2, h]() {
                        setParam(spec.name, QVariant(QRectF(x->value(), y->value(),
                                                            w2->value(), h->value())));
                    };
                    connect(x, qOverload<double>(&QDoubleSpinBox::valueChanged), this, update);
                    connect(y, qOverload<double>(&QDoubleSpinBox::valueChanged), this, update);
                    connect(w2, qOverload<double>(&QDoubleSpinBox::valueChanged), this, update);
                    connect(h, qOverload<double>(&QDoubleSpinBox::valueChanged), this, update);
                }
                break;
            }
            }
        }

        mainLayout->addWidget(groupBox);
    }

    // 添加实时预览开关
    auto *previewLayout = new QHBoxLayout();
    previewLayout->setContentsMargins(0, 4, 0, 0);

    auto *previewCheckBox = new QCheckBox(QStringLiteral("自动预览"));
    previewCheckBox->setChecked(m_autoPreviewEnabled);
    previewCheckBox->setToolTip(QStringLiteral("参数修改后自动执行算子并刷新图像"));
    connect(previewCheckBox, &QCheckBox::toggled, this, [this](bool checked) {
        setAutoPreviewEnabled(checked);
    });

    auto *previewLabel = new QLabel(QStringLiteral("（参数修改后自动执行）"));
    previewLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));

    previewLayout->addWidget(previewCheckBox);
    previewLayout->addWidget(previewLabel);
    previewLayout->addStretch();

    mainLayout->addLayout(previewLayout);
    mainLayout->addStretch();

    // 保存预览复选框引用，便于后续更新
    panel->setProperty("_previewCheckBox", QVariant::fromValue(previewCheckBox));

    return panel;
}

void HalconNode::updateAutoParamPanel(QWidget *panel)
{
    if (!panel) return;
    for (const auto &spec : m_paramSpecs) {
        QVariant cur = m_params.value(spec.name, spec.defaultValue);
        switch (spec.type) {
        case ParamType::Int:
            if (auto *w = panel->findChild<QSpinBox *>(spec.name)) {
                QSignalBlocker b(w);
                w->setValue(cur.toInt());
            }
            break;
        case ParamType::Double:
            if (auto *w = panel->findChild<QDoubleSpinBox *>(spec.name)) {
                QSignalBlocker b(w);
                w->setValue(cur.toDouble());
            }
            break;
        case ParamType::Bool:
            if (auto *w = panel->findChild<QCheckBox *>(spec.name)) {
                QSignalBlocker b(w);
                w->setChecked(cur.toBool());
            }
            break;
        case ParamType::String:
        case ParamType::FilePath:
            if (auto *w = panel->findChild<QLineEdit *>(spec.name)) {
                QSignalBlocker b(w);
                w->setText(cur.toString());
                if (spec.type == ParamType::String)
                    attachParamCandidates(w, spec.name);
                applyParamReferenceHint(w, this);
            }
            break;
        case ParamType::MultiLine:
            if (auto *w = panel->findChild<QPlainTextEdit *>(spec.name)) {
                QSignalBlocker b(w);
                w->setPlainText(cur.toString());
            }
            break;
        case ParamType::VariantList:
            if (auto *w = panel->findChild<QPlainTextEdit *>(spec.name)) {
                QSignalBlocker b(w);
                w->setPlainText(paramListEditorText(cur));
            }
            break;
        case ParamType::Enum:
            if (auto *w = panel->findChild<QComboBox *>(spec.name)) {
                QSignalBlocker b(w);
                w->setCurrentIndex(qBound(0, enumDisplayIndexForValue(spec, cur), w->count() - 1));
            }
            break;
        case ParamType::Point: {
            QPointF p = cur.toPointF();
            if (auto *x = panel->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_x"))) {
                QSignalBlocker b(x); x->setValue(p.x());
            }
            if (auto *y = panel->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_y"))) {
                QSignalBlocker b(y); y->setValue(p.y());
            }
            break;
        }
        case ParamType::Rect: {
            QRectF r = cur.toRectF();
            if (auto *x = panel->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_x"))) {
                QSignalBlocker b(x); x->setValue(r.x());
            }
            if (auto *y = panel->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_y"))) {
                QSignalBlocker b(y); y->setValue(r.y());
            }
            if (auto *w2 = panel->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_w"))) {
                QSignalBlocker b(w2); w2->setValue(r.width());
            }
            if (auto *h = panel->findChild<QDoubleSpinBox *>(spec.name + QStringLiteral("_h"))) {
                QSignalBlocker b(h); h->setValue(r.height());
            }
            break;
        }
        }
    }
}

