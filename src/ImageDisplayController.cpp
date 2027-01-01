#include "ImageDisplayController.h"

#include "NodeOverlayCollector.h"
#include "RoiGeometry.h"

#include "NodeBase.h"
#include "HalconNode.h"
#include "FlowScene.h"
#include "DataObject.h"
#include "NodeResultFields.h"
#include "GlobalVariableManager.h"
#include "SessionManager.h"

#include <QLabel>
#include <QImage>
#include <QRegularExpression>
#include <cmath>

namespace {
bool canvasWriteRefused()
{
    SessionManager *session = SessionManager::instance();
    return session && session->canvasEditShouldBeLocked(false);
}
}

ImageDisplayController::ImageDisplayController(HalconWindow *view, QLabel *sourceLabel,
                                               QObject *parent)
    : QObject(parent)
    , m_imageView(view)
    , m_sourceLabel(sourceLabel)
{
}

NodeBase *ImageDisplayController::resolveDisplayNode(NodeBase *fallbackNode) const
{
    // 最高优先级：下拉框选择（按场景独立记忆）
    if (m_sceneProvider) {
        if (FlowScene *scene = m_sceneProvider()) {
            if (m_selectedOutputNodes.contains(scene))
                return m_selectedOutputNodes.value(scene);
        }
    }
    // 次高优先级：画布选中节点
    if (m_canvasSelectionProvider) {
        if (NodeBase *canvasSelected = m_canvasSelectionProvider())
            return canvasSelected;
    }
    // 兜底
    return fallbackNode;
}

void ImageDisplayController::setDualViewEnabled(bool on)
{
    m_dualViewEnabled = on;
}

bool ImageDisplayController::showInputOnPrimary(NodeBase *moduleNode)
{
    if (!m_imageView || !moduleNode)
        return false;
    auto input = moduleNode->getInputData(0);
    if (!input)
        return false;
    const ImageFrame image = input->getImage();
    if (!image.IsInitialized())
        return false;
    m_imageView->setImage(image, tr("输入 - %1").arg(moduleNode->fullName()));
    m_imageView->clearOverlay();
    return true;
}

void ImageDisplayController::showImage(const ImageFrame &image, const QString &sourceName,
                                       NodeBase *overlaySource)
{
    if (!m_imageView || !image.IsInitialized())
        return;

    // 双画面（实装 4.4 口径）：右窗=完整结果，左窗=当前模块输入源；不再做镜像同步
    if (m_dualViewEnabled && m_secondaryView) {
        m_secondaryView->setImage(image, sourceName);
        if (overlaySource)
            m_secondaryView->setOverlay(collectOverlayFromNode(overlaySource));
        else
            m_secondaryView->clearOverlay();

        NodeBase *current = m_canvasSelectionProvider ? m_canvasSelectionProvider() : overlaySource;
        if (!showInputOnPrimary(current))
            m_imageView->clear();
        if (m_sourceLabel)
            m_sourceLabel->setText(QStringLiteral("图像来源: %1").arg(sourceName));
        return;
    }

    m_imageView->setImage(image, sourceName);
    if (overlaySource)
        m_imageView->setOverlay(collectOverlayFromNode(overlaySource));
    if (m_sourceLabel)
        m_sourceLabel->setText(QStringLiteral("图像来源: %1").arg(sourceName));
}

bool ImageDisplayController::displayNodeOutput(NodeBase *node)
{
    if (!node || !m_imageView)
        return false;
    auto outputData = node->getOutputData(0);
    if (!outputData)
        return false;
    const ImageFrame image = outputData->getImage();
    if (!image.IsInitialized())
        return false;

    if (m_dualViewEnabled && m_secondaryView) {
        m_secondaryView->setImage(image, node->fullName());
        m_secondaryView->setOverlay(collectOverlayFromNode(node));
        NodeBase *current = m_canvasSelectionProvider ? m_canvasSelectionProvider() : node;
        if (!showInputOnPrimary(current))
            m_imageView->clear();
        if (m_sourceLabel)
            m_sourceLabel->setText(QStringLiteral("图像来源: %1").arg(node->fullName()));
        return true;
    }

    showImage(image, node->fullName(), node);
    return true;
}


QVector<OverlayShape> ImageDisplayController::collectOverlayFromNode(NodeBase *node) const
{
    if (!node) return {};
    // 本轮结果变量快照（{elapsed} 只在执行器推送的 vars 里，节点参数表没有该键）
    const QVariantMap vars = m_resultVarsProvider ? m_resultVarsProvider(node) : QVariantMap();
    return collectNodeOverlay(node, vars);
}

void ImageDisplayController::setSelectedOutputNode(FlowScene *scene, NodeBase *node)
{
    if (!scene)
        return;
    if (node)
        m_selectedOutputNodes[scene] = node;
    else
        m_selectedOutputNodes.remove(scene);
}

NodeBase *ImageDisplayController::selectedOutputNode(FlowScene *scene) const
{
    return m_selectedOutputNodes.value(scene, nullptr);
}

void ImageDisplayController::clearSelection()
{
    m_selectedOutputNodes.clear();
}

void ImageDisplayController::removeScene(FlowScene *scene)
{
    if (!scene)
        return;
    m_selectedOutputNodes.remove(scene);
}

void ImageDisplayController::forgetNode(NodeBase *node)
{
    if (!node)
        return;
    // 显式显示源指向被删节点时必须**删键**而不是置空：resolveDisplayNode 对“键存在”
    // 直接返回其值，置空会让该场景此后一直解析到 nullptr、选中新节点也不再显示。
    for (auto it = m_selectedOutputNodes.begin(); it != m_selectedOutputNodes.end();) {
        if (it.value() == node)
            it = m_selectedOutputNodes.erase(it);
        else
            ++it;
    }

    const bool wasPicking = (m_roiPickNode == node);
    if (wasPicking)
        m_roiPickNode = nullptr;
    if (m_geometryRoiNode == node)
        m_geometryRoiNode = nullptr;
    if (m_searchRegionNode == node)
        m_searchRegionNode = nullptr;
    if (m_maskRegionNode == node)
        m_maskRegionNode = nullptr;
    if (m_coordinatePickNode == node)
        m_coordinatePickNode = nullptr;
    const bool wasMaskEditing = (m_maskEditNode == node);
    if (wasMaskEditing)
        stopMaskEdit();

    if (!m_imageView)
        return;
    if (wasPicking)
        m_imageView->setRoiEditable(false);
    if (wasMaskEditing)
        m_imageView->setMaskImage(QImage());
    // 当前画布上的 ROI 正属于被删节点：收起句柄与模板特征点，避免继续对着悬垂数据编辑
    if (!m_geometryRoiNode && !m_searchRegionNode && !m_maskRegionNode) {
        m_imageView->setRoiHandleEditEnabled(false);
        m_imageView->setFeaturePoints({});
        m_imageView->clearRoi();
    }
}

bool ImageDisplayController::showNodeGeometry(NodeBase *node, bool preferSearchRegion)
{
    if (!m_imageView)
        return false;
    stopMaskEdit();   // 切换选中对象/几何编辑时结束掩膜涂抹，避免写到上一个节点的掩膜
    HalconNode *hn = qobject_cast<HalconNode *>(node);
    if (!hn || hn->geometryRoiType() == RoiType::None) {
        m_geometryRoiNode = nullptr;
        m_searchRegionNode = nullptr;
        m_maskRegionNode = nullptr;
        m_coordinatePickNode = nullptr;
        m_imageView->clearRoi();
        m_imageView->setFeaturePoints({});
        m_imageView->setRoiHandleEditEnabled(false);
        return false;
    }

    // VM 口径：检测区域（搜索区域）是画布上的主编辑对象，模板框只作只读参照。
    // 多边形优先于矩形：有有效多边形（≥3 点）时显示多边形且不给句柄（重画走「绘制」）；
    // 否则真的设了矩形检测区域（宽高 > 1）才走这条；没设=整图搜索，退回编辑模板框。
    if (preferSearchRegion && hasSearchRegion(node)) {
        const QString polyText =
            hn->getParam(QStringLiteral("searchRegionPolygon")).toString().trimmed();
        const QVector<QPointF> polyPts = parseRoiPolygonText(polyText);
        const double col = hn->getParam(QStringLiteral("searchRegionCol")).toDouble();
        const double row = hn->getParam(QStringLiteral("searchRegionRow")).toDouble();
        const double w = hn->getParam(QStringLiteral("searchRegionWidth")).toDouble();
        const double h = hn->getParam(QStringLiteral("searchRegionHeight")).toDouble();
        if (polyPts.size() >= 3 || (w > 1.0 && h > 1.0)) {
            m_searchRegionNode = node;
            m_maskRegionNode = nullptr;
            m_geometryRoiNode = nullptr;
            m_roiPickNode = nullptr;
            m_coordinatePickNode = nullptr;
            m_imageView->setRoiEditable(false);
            m_imageView->setRoiColor(QColor(0, 200, 255));
            if (polyPts.size() >= 3) {
                RoiShape s;
                s.type = RoiType::Polygon;
                s.points = polyPts;
                m_imageView->setRoiShape(s);
                m_imageView->setFeaturePoints(hn->editorFeaturePoints());
                m_imageView->setRoiHandleEditEnabled(false);
            } else {
                RoiShape s;
                s.type = RoiType::Rect;
                s.p1 = QPointF(col, row);
                s.p2 = QPointF(col + w, row + h);
                m_imageView->setRoiShape(s);
                m_imageView->setFeaturePoints(hn->editorFeaturePoints());
                m_imageView->setRoiHandleEditEnabled(true);
            }
            return true;
        }
    }
    m_geometryRoiNode = node;
    m_searchRegionNode = nullptr;
    m_maskRegionNode = nullptr;
    m_roiPickNode = nullptr;                 // 与"取点"互斥
    m_coordinatePickNode = nullptr;
    m_imageView->setRoiEditable(false);      // 只拖句柄，不进入重画模式
    m_imageView->setRoiColor(QColor(0, 200, 80));
    m_imageView->setRoiShape(hn->geometryRoi());
    m_imageView->setFeaturePoints(hn->editorFeaturePoints());   // 主画布也能看到模板特征点
    m_imageView->setRoiHandleEditEnabled(true);
    return true;
}

bool ImageDisplayController::hasSearchRegion(NodeBase *node)
{
    HalconNode *hn = qobject_cast<HalconNode *>(node);
    return hn && hn->hasParam(QStringLiteral("searchRegionWidth"))
           && hn->hasParam(QStringLiteral("searchRegionHeight"));
}

bool ImageDisplayController::showNodeSearchRegion(NodeBase *node)
{
    if (!m_imageView || !hasSearchRegion(node))
        return false;
    HalconNode *hn = qobject_cast<HalconNode *>(node);
    stopMaskEdit();
    m_searchRegionNode = node;
    m_geometryRoiNode = nullptr;
    m_maskRegionNode = nullptr;
    m_roiPickNode = nullptr;
    m_coordinatePickNode = nullptr;
    const QString polyText =
        hn->getParam(QStringLiteral("searchRegionPolygon")).toString().trimmed();
    const QVector<QPointF> polyPts = parseRoiPolygonText(polyText);
    m_imageView->setRoiEditable(false);
    m_imageView->setRoiColor(QColor(0, 200, 255));
    m_imageView->setFeaturePoints(hn->editorFeaturePoints());
    if (polyPts.size() >= 3) {
        RoiShape s;
        s.type = RoiType::Polygon;
        s.points = polyPts;
        m_imageView->setRoiShape(s);
        m_imageView->setRoiHandleEditEnabled(false);   // 顶点不拖：重画走「绘制」
        return true;
    }
    const double col = hn->getParam(QStringLiteral("searchRegionCol")).toDouble();
    const double row = hn->getParam(QStringLiteral("searchRegionRow")).toDouble();
    const double w = hn->getParam(QStringLiteral("searchRegionWidth")).toDouble();
    const double h = hn->getParam(QStringLiteral("searchRegionHeight")).toDouble();
    RoiShape s;
    s.type = RoiType::Rect;
    s.p1 = QPointF(col, row);
    s.p2 = QPointF(col + qMax(0.0, w), row + qMax(0.0, h));
    m_imageView->setRoiShape(s);
    m_imageView->setRoiHandleEditEnabled(true);
    return true;
}

bool ImageDisplayController::startRoiPick(NodeBase *node)
{
    if (!m_imageView || !node)
        return false;
    stopMaskEdit();
    m_roiPickNode = node;
    m_geometryRoiNode = nullptr;             // 取点期间不再同时编辑几何
    m_searchRegionNode = nullptr;
    m_maskRegionNode = nullptr;
    m_coordinatePickNode = nullptr;
    // 旧 FindLine/FindCircle/CaliperMeasure 取点节点已随 HALCON 链路退役；
    // 现役测量节点统一走几何 ROI 编辑（startGeometryPick）。
    m_imageView->setRoiEditable(true, RoiType::Line);
    return true;
}

bool ImageDisplayController::startSearchRegionPick(NodeBase *node, bool polygon)
{
    if (!m_imageView || !hasSearchRegion(node))
        return false;
    // 与「取点」「几何编辑」互斥：三者只允许一个在画布上活跃，否则句柄互相抢点击。
    stopMaskEdit();
    m_roiPickNode = nullptr;
    m_geometryRoiNode = nullptr;
    m_maskRegionNode = nullptr;
    m_searchRegionNode = node;
    m_coordinatePickNode = nullptr;
    m_imageView->setRoiColor(QColor(0, 200, 255));   // 青色 = 检测区域（绿框是模板）
    m_imageView->clearRoi();
    m_imageView->setRoiEditable(true, polygon ? RoiType::Polygon : RoiType::Rect);
    return true;
}

bool ImageDisplayController::startMaskRegionPick(NodeBase *node)
{
    if (!m_imageView || !node)
        return false;
    HalconNode *hn = qobject_cast<HalconNode *>(node);
    if (!hn)
        return false;
    bool hasParam = false;
    for (const ParamSpec &s : hn->paramSpecs()) {
        if (s.name == QLatin1String("maskRegionPolygon")) {
            hasParam = true;
            break;
        }
    }
    if (!hasParam)
        return false;
    stopMaskEdit();
    m_roiPickNode = nullptr;
    m_geometryRoiNode = nullptr;
    m_searchRegionNode = nullptr;
    m_coordinatePickNode = nullptr;
    m_maskRegionNode = node;
    m_imageView->setRoiColor(QColor(230, 80, 80));   // 红色 = 屏蔽区
    m_imageView->clearRoi();
    m_imageView->setRoiEditable(true, RoiType::Polygon);
    return true;
}

bool ImageDisplayController::startTemplateRoiPick(NodeBase *node, bool rotatedRect)
{
    if (!m_imageView)
        return false;
    HalconNode *hn = qobject_cast<HalconNode *>(node);
    if (!hn || hn->geometryRoiType() == RoiType::None)
        return false;
    stopMaskEdit();
    m_roiPickNode = nullptr;
    m_searchRegionNode = nullptr;
    m_maskRegionNode = nullptr;
    m_geometryRoiNode = node;
    m_coordinatePickNode = nullptr;
    m_imageView->setRoiColor(QColor(0, 200, 80));    // 绿色 = 模板框
    m_imageView->clearRoi();
    m_imageView->setRoiEditable(true, rotatedRect ? RoiType::RotatedRect : RoiType::Rect);
    return true;
}

bool ImageDisplayController::startCoordinatePick(NodeBase *node, int field)
{
    if (!m_imageView || !hasSearchRegion(node))
        return false;
    stopMaskEdit();
    m_roiPickNode = nullptr;
    m_geometryRoiNode = nullptr;
    m_maskRegionNode = nullptr;
    m_searchRegionNode = node;
    m_coordinatePickNode = node;
    m_coordinatePickField = qBound(0, field, 3);
    m_imageView->setRoiColor(QColor(0, 200, 255));
    m_imageView->clearRoi();
    m_imageView->setRoiEditable(true, RoiType::Point);
    return true;
}

bool ImageDisplayController::startGeometryPick(NodeBase *node)
{
    if (!m_imageView || !node)
        return false;
    HalconNode *hn = qobject_cast<HalconNode *>(node);
    if (!hn || hn->geometryRoiType() == RoiType::None)
        return false;
    stopMaskEdit();
    m_roiPickNode = nullptr;
    m_searchRegionNode = nullptr;
    m_maskRegionNode = nullptr;
    m_coordinatePickNode = nullptr;
    m_geometryRoiNode = node;
    // ROI 坐标基于输入图像；先切到输入图，避免"输出图尺寸不同导致框错位"。
    showInputOnPrimary(node);
    m_imageView->setMaskEditable(false);
    m_imageView->setRoiColor(QColor(0, 200, 80));
    m_imageView->clearRoi();
    m_imageView->setRoiEditable(true, hn->geometryRoiType());
    return true;
}

bool ImageDisplayController::startMaskEdit(NodeBase *node)
{
    if (!m_imageView || !node)
        return false;
    HalconNode *hn = qobject_cast<HalconNode *>(node);
    if (!hn || !hn->supportsMaskEdit())
        return false;
    m_roiPickNode = nullptr;
    m_geometryRoiNode = nullptr;
    m_searchRegionNode = nullptr;
    m_maskRegionNode = nullptr;
    m_coordinatePickNode = nullptr;
    m_maskEditNode = node;
    showInputOnPrimary(node);   // 掩膜与输入图同尺寸、同坐标系
    m_imageView->setRoiEditable(false);
    m_imageView->clearRoi();
    m_imageView->setMaskImage(hn->editMask());
    m_imageView->ensureMaskForCurrentImage();
    m_imageView->setMaskEditable(true);
    return true;
}

void ImageDisplayController::stopMaskEdit()
{
    if (m_imageView) {
        m_imageView->setMaskEditable(false);
        m_imageView->setMaskImage(QImage());   // 取消/切换后不残留上一节点掩膜叠加
    }
    m_maskEditNode = nullptr;
}

bool ImageDisplayController::writeMaskBack()
{
    if (!m_maskEditNode || !m_imageView)
        return false;
    if (canvasWriteRefused())
        return false;
    HalconNode *hn = qobject_cast<HalconNode *>(m_maskEditNode);
    if (!hn)
        return false;
    hn->setEditMask(m_imageView->maskImage());
    return true;
}

NodeBase *ImageDisplayController::writeRoiToNode(const RoiShape &shape)
{
    if (canvasWriteRefused()) {
        if (m_imageView)
            m_imageView->setRoiEditable(false);
        return nullptr;
    }
    // 检测区域单字段取点（VM 每个输入框右侧的取点按钮）：单击图像 → 按字段写回。
    if (m_coordinatePickNode && shape.type == RoiType::Point) {
        NodeBase *node = m_coordinatePickNode;
        m_coordinatePickNode = nullptr;
        HalconNode *hn = qobject_cast<HalconNode *>(node);
        if (!hn)
            return nullptr;
        int col = hn->getParam(QStringLiteral("searchRegionCol")).toInt();
        int row = hn->getParam(QStringLiteral("searchRegionRow")).toInt();
        int w = hn->getParam(QStringLiteral("searchRegionWidth")).toInt();
        int h = hn->getParam(QStringLiteral("searchRegionHeight")).toInt();
        const RoiFieldPick pick = RoiGeometry::applyFieldPick(
            col, row, w, h, m_coordinatePickField, shape.p1);
        col = pick.col;
        row = pick.row;
        w = pick.width;
        h = pick.height;
        if (FlowScene *fs = hn->flowSceneRef())
            fs->recordUndo();
        hn->setParam(QStringLiteral("searchRegionCol"), col);
        hn->setParam(QStringLiteral("searchRegionRow"), row);
        hn->setParam(QStringLiteral("searchRegionWidth"), w);
        hn->setParam(QStringLiteral("searchRegionHeight"), h);
        // 单字段取点写的是矩形区域：清掉旧多边形，否则"多边形优先"会遮掉新写的矩形
        hn->setParam(QStringLiteral("searchRegionPolygon"), QString());
        if (m_imageView) {
            m_imageView->setRoiEditable(false);
            if (w > 1 && h > 1) {
                RoiShape rect;
                rect.type = RoiType::Rect;
                rect.p1 = QPointF(col, row);
                rect.p2 = QPointF(col + w, row + h);
                m_imageView->setRoiShape(rect);
                m_imageView->setRoiHandleEditEnabled(true);
            } else {
                m_imageView->clearRoi();
                m_imageView->setRoiHandleEditEnabled(false);
            }
        }
        return node;
    }

    // P1-8：主画布绘制 ROI 级屏蔽区——每次画一块，追加到 maskRegionPolygon（';' 分隔）。
    if (m_maskRegionNode && shape.type == RoiType::Polygon) {
        HalconNode *hn = qobject_cast<HalconNode *>(m_maskRegionNode);
        if (hn && shape.points.size() >= 3) {
            if (FlowScene *fs = hn->flowSceneRef())
                fs->recordUndo();
            QStringList pts;
            pts.reserve(shape.points.size());
            for (const QPointF &p : shape.points)
                pts << QStringLiteral("%1,%2").arg(int(p.x() + 0.5)).arg(int(p.y() + 0.5));
            QString all =
                hn->getParam(QStringLiteral("maskRegionPolygon")).toString().trimmed();
            if (!all.isEmpty())
                all += QLatin1Char(';');
            all += pts.join(QLatin1Char(' '));
            hn->setParam(QStringLiteral("maskRegionPolygon"), all);
            if (m_imageView) {
                m_imageView->setRoiEditable(false);
                m_imageView->setRoiShape(shape);
                m_imageView->setRoiHandleEditEnabled(false);
            }
        }
        return hn;
    }

    // B3：主画布"搜索区域"编辑——多边形与矩形都写回 searchRegion*（只写参数，
    // 不打断执行线程，下一轮生效）。VM 的「检测区域」是多边形优先于矩形。
    if (m_searchRegionNode && shape.type == RoiType::Polygon) {
        HalconNode *hn = qobject_cast<HalconNode *>(m_searchRegionNode);
        if (hn && shape.points.size() >= 3) {
            if (FlowScene *fs = hn->flowSceneRef())
                fs->recordUndo();
            QStringList pts;
            pts.reserve(shape.points.size());
            for (const QPointF &p : shape.points)
                pts << QStringLiteral("%1,%2").arg(int(p.x() + 0.5)).arg(int(p.y() + 0.5));
            hn->setParam(QStringLiteral("searchRegionPolygon"), pts.join(QLatin1Char(' ')));
            hn->setParam(QStringLiteral("searchRegionWidth"), 0);
            hn->setParam(QStringLiteral("searchRegionHeight"), 0);
            if (m_imageView) {
                m_imageView->setRoiEditable(false);
                m_imageView->setRoiShape(shape);
                m_imageView->setRoiHandleEditEnabled(false);   // 顶点不拖：重画走「绘制」
            }
        }
        return hn;
    }
    // B3：主画布"搜索区域"编辑——写回 4 个参数（只写参数，不打断执行线程，下一轮生效）
    if (m_searchRegionNode && shape.type == RoiType::Rect) {
        HalconNode *hn = qobject_cast<HalconNode *>(m_searchRegionNode);
        if (hn) {
            const QRectF b = QRectF(shape.p1, shape.p2).normalized();
            if (b.width() > 1.0 && b.height() > 1.0) {
                if (FlowScene *fs = hn->flowSceneRef())
                    fs->recordUndo();
                hn->setParam(QStringLiteral("searchRegionCol"), int(b.x() + 0.5));
                hn->setParam(QStringLiteral("searchRegionRow"), int(b.y() + 0.5));
                hn->setParam(QStringLiteral("searchRegionWidth"), qMax(1, int(b.width() + 0.5)));
                hn->setParam(QStringLiteral("searchRegionHeight"), qMax(1, int(b.height() + 0.5)));
                // 画矩形 = 放弃旧多边形：留着它会让"多边形优先"把刚画的矩形完全遮掉。
                hn->setParam(QStringLiteral("searchRegionPolygon"), QString());
                if (m_imageView) {
                    m_imageView->setRoiShape(shape);
                    m_imageView->setRoiEditable(false);
                    m_imageView->setRoiHandleEditEnabled(true);   // 画完继续拖角点微调
                }
            }
            return hn;
        }
    }

    // B3：主画布几何编辑（不是"取点"）——写回 applyGeometryRoi，节点保持可继续拖。
    if (m_geometryRoiNode && shape.type != RoiType::None) {
        HalconNode *hn = qobject_cast<HalconNode *>(m_geometryRoiNode);
        if (hn && hn->geometryRoiType() != RoiType::None) {
            if (FlowScene *fs = hn->flowSceneRef())
                fs->recordUndo();
            hn->applyGeometryRoi(shape);
            if (m_imageView) {
                m_imageView->setRoiEditable(false);
                m_imageView->setRoiShape(hn->geometryRoi());
                m_imageView->setRoiHandleEditEnabled(true);
            }
            return hn;
        }
    }

    NodeBase *node = m_roiPickNode;
    m_roiPickNode = nullptr;
    if (m_imageView) {
        m_imageView->setRoiEditable(false);
    }
    if (!node || shape.type == RoiType::None) {
        return nullptr;
    }

    // 旧线/圆/卡尺节点的直接取点分支已随 HALCON 链路退役；现役节点由几何 ROI 路径写回。
    Q_UNUSED(shape);
    return nullptr;
}
