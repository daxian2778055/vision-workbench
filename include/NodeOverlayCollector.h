#pragma once

#include "HalconWindow.h"   // OverlayShape

#include <QVariantMap>
#include <QVector>

class NodeBase;

/// 节点结果 → 叠加图元（WS-17：从 ImageDisplayController::collectOverlayFromNode 抽出）。
/// 界面图像显示与「输出图像」渲染图保存共用这一份收集逻辑，保证渲染内容与界面一致。
/// vars 为本轮结果变量快照（{elapsed}/{结果键} 优先从这里取；缺省时回退读节点参数表）。
QVector<OverlayShape> collectNodeOverlay(NodeBase *node, const QVariantMap &vars);
