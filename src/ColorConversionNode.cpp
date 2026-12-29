#include "ColorConversionNode.h"
#include "NodeResultFields.h"   // Y2：unknownExceptionReason
#include "Port.h"
#include "DataObject.h"
#include "Connection.h"
#include "FlowScene.h"
#include "OpencvUtil.h"
#include <opencv2/imgproc.hpp>
#include "ImageFrame.h"
#include <QDebug>
#include <QVBoxLayout>
#include <QLabel>
#include <QComboBox>
#include <QLineEdit>
#include <QPointer>
#include <QTimer>
#include <QSignalBlocker>
#include "AppLog.h"


ColorConversionNode::ColorConversionNode(QObject *parent)
    : HalconNode(parent)
{
    // 原 m_conversionType(RGB_TO_GRAY) 的默认值已移入 init()（参数表 = 唯一来源）
}

ColorConversionNode::~ColorConversionNode()
{}

void ColorConversionNode::init()
{
    setName(QStringLiteral("颜色转换"));
    m_type = IMAGE_PROCESSING;

    // 添加输入端口 - 图像数据（非图像获取算子必须有输入图像参数）
    addInputPort(QStringLiteral("输入图像"));

    // 添加输出端口 - 转换后的图像（一个红点代表所有输出参数）
    addOutputPort(QStringLiteral("输出图像"));

    // S1：参数默认值（原为构造函数里的成员初值 RGB_TO_GRAY）
    m_params[QStringLiteral("conversionType")] = static_cast<int>(RGB_TO_GRAY);

    // 初始化默认参数
    m_params["conversionType"] = static_cast<int>(RGB_TO_GRAY);
    m_params["moduleStatus"] = false; // 模块状态（bool量）
    // 声明式参数：转换类型是配置（由自定义面板编辑），必须登记 spec；
    // 否则改它不推进配置版本，也不进描述契约。
    registerParams({makeEnumParam(QStringLiteral("conversionType"),
                                  static_cast<int>(RGB_TO_GRAY), getAvailableConversions(),
                                  QStringLiteral("转换类型"))});
    setParamTooltip(QStringLiteral("conversionType"),
                    QStringLiteral("选择色彩空间转换方向（RGB 与灰度/HSV/HSL 互转），算子内部自动拆分与合并通道"));
}

bool ColorConversionNode::process()
{
    // 自定义 process() 不经过 HalconNode::process() 的清场：每轮先清空上一轮输出，
    // 避免本轮失败（空输入/非法通道等）时下游仍读到上一轮图像。
    m_outputImage.Clear();
    clearAllOutputData();
    const auto fail = [this](const QString &why) {
        m_params[QStringLiteral("lastError")] = why;
        m_params[QStringLiteral("moduleStatus")] = false;
        return false;
    };
    try {
        // 输入来源：优先参数里用户指定的节点输出（兼容旧面板），否则端口 0。
        ImageFrame inputImage;
        if (m_params.contains(QStringLiteral("inputImageSource"))) {
            const QVariant sourceData = m_params[QStringLiteral("inputImageSource")];
            if (sourceData.canConvert<QPair<NodeBase *, int>>()) {
                const auto pair = sourceData.value<QPair<NodeBase *, int>>();
                if (pair.first && pair.second >= 0) {
                    if (const ConstDataObjectPtr data = pair.first->getOutputData(pair.second))
                        inputImage = data->getImage();
                }
            }
        }
        if (!inputImage.IsInitialized()) {
            if (!m_inputData.contains(0) || !m_inputData[0])
                return fail(QStringLiteral("颜色转换：未提供输入图像"));
            inputImage = m_inputData[0]->getImage();
        }
        if (!inputImage.IsInitialized())
            return fail(QStringLiteral("颜色转换：输入图像未初始化"));

        const cv::Mat &src = inputImage.mat();
        const int channelCount = src.channels();
        if (channelCount != 1 && channelCount != 3) {
            return fail(QStringLiteral("颜色转换：仅支持单通道或三通道图像（当前 %1 通道）")
                            .arg(channelCount));
        }
        const ConversionType conversionType =
            static_cast<ConversionType>(getParam(QStringLiteral("conversionType")).toInt());

        cv::Mat dst;
        switch (conversionType) {
        case RGB_TO_GRAY: {
            if (channelCount == 1)
                return fail(QStringLiteral("颜色转换：RGB→灰度要求多通道输入，当前已是单通道"));
            if (channelCount == 3)
                cv::cvtColor(src, dst, cv::COLOR_BGR2GRAY);
            else
                return fail(QStringLiteral("颜色转换：RGB→灰度不支持 %1 通道输入").arg(channelCount));
            break;
        }
        case RGB_TO_HSV:
        case RGB_TO_HSL: {
            if (channelCount != 3)
                return fail(QStringLiteral("颜色转换：RGB→HSV/HSL 要求 3 通道输入，当前 %1 通道")
                                .arg(channelCount));
            cv::cvtColor(src, dst, conversionType == RGB_TO_HSV
                                      ? cv::COLOR_BGR2HSV_FULL
                                      : cv::COLOR_BGR2HLS_FULL);
            break;
        }
        case GRAY_TO_RGB: {
            if (channelCount == 1)
                cv::cvtColor(src, dst, cv::COLOR_GRAY2BGR);
            else
                dst = src.clone();
            break;
        }
        case HSV_TO_RGB:
        case HSL_TO_RGB: {
            if (channelCount != 3)
                return fail(QStringLiteral("颜色转换：HSV/HSL→RGB 要求 3 通道输入，当前 %1 通道")
                                .arg(channelCount));
            cv::cvtColor(src, dst, conversionType == HSV_TO_RGB
                                      ? cv::COLOR_HSV2BGR_FULL
                                      : cv::COLOR_HLS2BGR_FULL);
            break;
        }
        default:
            return fail(QStringLiteral("颜色转换：未知的转换类型"));
        }
        if (dst.empty())
            return fail(QStringLiteral("颜色转换：输出图像为空"));

        const ImageFrame outputImage(dst);
        m_outputImage = outputImage;
        auto outputData = QSharedPointer<DataObject>::create();
        outputData->setImage(outputImage);
        setOutputData(0, outputData);
        m_params[QStringLiteral("moduleStatus")] = true;
        emit imageConverted(outputImage);
        return true;
    } catch (const std::exception &e) {
        VFP_DEBUG << "Exception in ColorConversionNode::process():" << e.what();
        return fail(QStringLiteral("颜色转换失败: %1").arg(QString::fromUtf8(e.what())));
    } catch (...) {
        VFP_DEBUG << "Unknown exception in ColorConversionNode::process()";
        return fail(unknownExceptionReason());
    }
}

QStringList ColorConversionNode::getAvailableConversions() const
{
    return {
        "RGB转灰度",
        "RGB转HSV",
        "RGB转HSL",
        "灰度转RGB",
        "HSV转RGB",
        "HSL转RGB"
    };
}

QWidget *ColorConversionNode::createParamPanel()
{
    try {
        QWidget *panel = new QWidget();
        QVBoxLayout *layout = new QVBoxLayout(panel);
        
        // 输入图像选择（非图像获取算子必须有输入图像参数）
        QLabel *inputImageLabel = new QLabel("输入图像:");
        QComboBox *inputImageCombo = new QComboBox();
        inputImageCombo->setObjectName("inputImageCombo");
        
        // 颜色转换类型选择
        QLabel *conversionTypeLabel = new QLabel("转换类型:");
        QComboBox *conversionTypeCombo = new QComboBox();
        // objectName = 参数名：updateParamPanel 按名字具名查找（无名 findChild 会恒命中第一个下拉框）
        conversionTypeCombo->setObjectName(QStringLiteral("conversionType"));
        conversionTypeCombo->addItems(getAvailableConversions());
        conversionTypeCombo->setCurrentIndex(getParam(QStringLiteral("conversionType")).toInt());
        
        // AH8b：三参数 connect 无 context，节点先删而面板后删时 lambda 的裸 this 会 UAF。
        // 守卫必须前置到 connect 之前并作为 context 之外的一层防线。
        QPointer<ColorConversionNode> selfGuard(this);

        // 连接信号
        connect(conversionTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), panel, [=](int index) {
            if (!selfGuard) return;
            setParam(QStringLiteral("conversionType"), index);
        });
        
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
        layout->addWidget(conversionTypeLabel);
        layout->addWidget(conversionTypeCombo);
        
        // 延迟初始化输入图像下拉菜单，确保能获取到场景
        // 上下文对象=inputImageCombo：面板销毁时这条待定定时器必须一起取消（推进计划 §3.26 U-20）
        QTimer::singleShot(100, inputImageCombo, [=]() {   // AH8b：selfGuard 已前置
            if (!selfGuard) {
                return;              // 节点已亡：这次延迟初始化不再有意义
            }
            // 从参数中获取当前选择
            QVariant currentSelection;
            if (m_params.contains("inputImageSource")) {
                currentSelection = m_params["inputImageSource"];
            }
            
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
                            QList<Port*> outputPorts = node->outputPorts();
                            for (int j = 0; j < outputPorts.size(); ++j) {
                                Port *outputPort = outputPorts[j];
                                ConstDataObjectPtr outputData = node->getOutputData(j);
                                
                                VFP_DEBUG << "  Port:" << outputPort->name() << "outputData:" << (outputData ? "valid" : "null");
                                
                                // 检查输出数据是否存在
                                if (outputData) {
                                    // 将枚举类型转换为整数输出
                                    VFP_DEBUG << "  Data type:" << static_cast<int>(outputData->getType());
                                    // 检查输出对象是否带图像（B1：聚合端口的主类型可能是 Measure/Number）
                                    if (outputData->getImage().IsInitialized()) {
                                        QString itemText = QString("%1 [%2] - %3").arg(node->name()).arg(node->moduleId()).arg(outputPort->name());
                                        inputImageCombo->addItem(itemText, QVariant::fromValue(QPair<NodeBase*, int>(node, j)));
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
            
            // 从参数中恢复选择
            if (currentSelection.isValid() && currentSelection.canConvert<QPair<NodeBase*, int>>()) {
                QPair<NodeBase*, int> pair = currentSelection.value<QPair<NodeBase*, int>>();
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

void ColorConversionNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    
    try {
        QComboBox *conversionTypeCombo = panel->findChild<QComboBox *>(QStringLiteral("conversionType"));
        if (conversionTypeCombo) {
            QSignalBlocker blocker(conversionTypeCombo);
            conversionTypeCombo->setCurrentIndex(getParam(QStringLiteral("conversionType")).toInt());
        }
    } catch (const std::exception &e) {
        VFP_DEBUG << "Exception in updateParamPanel:" << e.what();
    } catch (...) {
        VFP_DEBUG << "Unknown exception in updateParamPanel";
    }
}

void ColorConversionNode::displayImage()
{
    try {
        // 显示输出图像
        ConstDataObjectPtr outputData = getOutputData(0);
        if (outputData) {
            ImageFrame image = outputData->getImage();
            if (image.IsInitialized()) {
                // 这里可以添加图像显示逻辑
                VFP_DEBUG << "Displaying image from ColorConversionNode";
            }
        }
    } catch (const std::exception &e) {
        VFP_DEBUG << "Exception in displayImage:" << e.what();
    } catch (...) {
        VFP_DEBUG << "Unknown exception in displayImage";
    }
}

bool ColorConversionNode::execute()
{
    // 必须走基类：NodeBase::execute() 负责轮首复位 resultNg、异常保护、
    // 本轮耗时自测，以及统一的「结果显示 → 结果判断」。
    // 旧实现直接 return process() 会绕过以上全部（该节点配结果判断不生效、NG 态跨轮残留）。
    return HalconNode::execute();
}

QString ColorConversionNode::name() const
{
    return "ColorConversionNode";
}

NodeBase::NodeType ColorConversionNode::type() const
{
    return IMAGE_PROCESSING;
}

void ColorConversionNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类加锁 + 校验）。
    // 旧实现只处理 conversionType 且**不调基类** ⇒ 其它键的写入被静默丢弃（旁路，已纠正）。
    HalconNode::setParam(name, value);
}

// 说明：原 getParam 重写已**整段删除**——它对 conversionType 返回成员（绕过参数表的旁路）、
// 对其它键返回空 QVariant（**吞掉**基类结果）。删除后一律走基类 getParam（参数表 = 唯一来源）。

QJsonObject ColorConversionNode::toJson() const
{
    QJsonObject json = HalconNode::toJson();
    // 顶层键保留（老读取方兼容），值取自参数表（唯一来源）；executionSuccess 是执行结果，保持原样
    json["conversionType"] = QJsonValue::fromVariant(getParam(QStringLiteral("conversionType")));
    json["executionSuccess"] = m_executionSuccess.load(std::memory_order_relaxed);
    return json;
}

void ColorConversionNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // conversionType 由基类从 params 恢复（唯一来源）
    // 兼容更早方案：该键曾只存在顶层（无 params 段）。旧实现是 contains 守卫 + 保留成员原值
    // ⇒ 缺键**保留原值**，故保留 contains 守卫。
    if (!json.contains(QStringLiteral("params")) && json.contains("conversionType")) {
        setParam(QStringLiteral("conversionType"), json.value("conversionType").toVariant());
    }
    // 恢复执行状态
    if (json.contains("executionSuccess")) {
        m_executionSuccess = json["executionSuccess"].toBool();
    }
}