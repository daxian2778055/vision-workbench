#pragma once

#include <QString>
#include <QStringList>
#include <QLatin1String>
#include <QVector>

/// 算子「判红原因」字段的唯一口径（U-18）。
///
/// 背景：算子判红时输出端口会被 HalconNode 的失败分支整体清空，原因只能留在参数表里的
/// 结果字段（发布侧见 FlowExecutor 的失败轮快照，显示侧见 ResultTablePanel 的失败行）。
/// 判定必须**单点定义**：发布侧（挑哪些键推给面板）与作废侧（每轮开始清掉上一轮的原因）
/// 用的是同一个谓词，两处各写一遍就会漏项。
///
/// 未知异常（非 std::exception）的统一原因串（2026-10-26）：`catch (...)` 拿不到 what()，
/// 但"红了没有原因"同样不可接受。集中一处，避免二十个节点各写一遍（中文重复闸也会拦）。
inline QString unknownExceptionReason()
{
    return QStringLiteral("未知异常（非 std::exception），详见日志");
}

/// 规则：键 == "lastError" 或以 "Note" 结尾。
/// 依据（2026-12-27 重测的写侧站点表，共 539 处）：lastError 436 / *Note 68 / trainStatus 35。新增站点为发送数据节点四类失败原因、子流程调用点失败原因（含执行器同步写回）及测量/几何族、OpenCV 日常算法族、识别/分类/跟踪族、裁剪/图像运算/分类训练/特征检索、缺陷/异常检测族、位置修正/坐标变换/距离族、DNN 分类/检测/流水线计数，以及角度/卡尺/相机标定/畸变校正/直线与圆拟合直接 run 原因复位与有限性守卫；灰度统计/自适应阈值/边缘检测/形态学/Blob/图像旋转直接 run 入口作废旧原因并在缺图轮写原因判红；特征匹配/模板匹配直接 run 入口作废旧原因，缺图与无模板/加载失败/尺寸无效等早退轮写原因并清场；特征匹配软 NG（内点/内点率不达标）保留位姿读数并写原因；写入文件直接 run 缺图/4 通道/写盘失败/异常写原因判红并作废上一轮保存路径；预处理族（缩放/镜像/平移/模糊/中值/灰度与对比度拉伸/锐化/直方图均衡/求反/类型转换/减除/除法）直接 run 入口作废旧原因，缺图写原因判红；通道拆分自定义 process 入口同样作废旧原因；公式求值失败判红写原因，筛选/排序/协议解析/分类直接 run 入口作废旧原因；卡尺 clearReadings 同时作废 judgeNote；遵循 VisionIntegrationPolicy，未改动未注册 HALCON 旧算子源码。 2026-12-23 零 HALCON 迁移（ADR-20261223）：ChannelSplit/ChannelMerge 失败分支收敛到文件内 fail lambda、DeepOCR 改由插件客户端返回错误后写 lastError，静态写站点由 lastError 432 / *Note 66 / trainStatus 35 变为 425 / 65 / 35；每个失败出口仍显式写原因，未新增静默失败。 2026-12-24 外部审核离线项（EXEC-20261224-191）：拟合/模板/缺陷图像输入统一 8 位契约（非 8 位显式判红写原因）、缺陷黄金图尺寸不符判红、MVS 未知像素格式显式失败，新增 lastError 写站点 6 处（426→432），*Note 与 trainStatus 不变。 2026-12-24 外部审核离线项（EXEC-20261224-194）：异常检测补 8 位契约（非 8 位显式判红写原因），新增 lastError 写站点 1 处（432→433），*Note 与 trainStatus 不变。 2026-12-25 OP-051（EXEC-20261225-06）：直线/圆拟合图像路径改 Otsu 自动阈值并对灰度均一输入显式判红，新增 lastError 写站点 2 处（433→435），*Note 与 trainStatus 不变。 2026-12-27 输出图像对齐 VM 4.4（EXEC-20261227-03）：触发变量无效、磁盘空间不足各写 lastError（435→437），未存图说明与登记失败写 saveNote（*Note 65→67）。 2026-12-27 WS-19 后台存图（EXEC-20261227-09）：输出图像默认改入后台存图队列，队列满写 lastError、入队成功写 saveNote（“已进入存图队列”），大文件存图与同步保存分支各补一处输入图像为空判红，新增 lastError 3 处（437→440）、*Note 1 处（67→68），trainStatus 不变。 2026-12-28 WS-22（EXEC-20261227-12）：写入文件命名规则解析失败（路径为空）写 lastError 判红，新增 lastError 写站点 1 处（440→441），*Note 与 trainStatus 不变。 2026-12-29 WS-17（EXEC-20261227-16）：输出图像存图路径收敛到 saveFrames 统一写 lastError（多帧/渲染图失败共用同一出口），lastError 写站点 441→436（-5），*Note 与 trainStatus 不变。
/// 2026-12-04 审核修正后口径为共 316 处：lastError 235 / *Note 47 / trainStatus 34；当时新增站点为数据分类无效输入显式写原因。
/// 接收数据有效性门控将 lastDataNote 的成功/失败出口合并，较上一表减少 1 处写侧站点。
/// AG4c 新增 1 处 lastError：写入文件目标经目录联接指向方案目录之外时拒绝写入。
/// X2 新增 3 处 lastError：卡尺图转换失败、卡尺信号点不足、边缘图转换失败。
/// X3 新增 1 处 calibNote：标定输入图转 Mat 失败。
/// 较上次 207 增 3：ChannelSplit/ChannelMerge 的失败路径补写 lastError（复核 P3），
/// 使现场红节点有可读原因；总数与分项同步，旧记照抄在下方。
/// 2026-11-18 的 +10 来自新增 OutputImageNode：保存路径/目录/写盘失败与三处 catch 均写原因。
/// 上一次 +3 来自算子盲区补审：AreaNode 无区域判红与 catch、DataCode2DNode 空串判红与 catch。
/// 数字一律以 `python tools/reason_key_sites.py` 的输出为准（`--check` 会与本注释比对，
/// 不一致退出 1）——早先写"一次性脚本、不入库"导致数值无法复现，已改成入库脚本。
/// 旧记（原文照抄）：共 84 处：lastError 50 / calibNote 24 / matchNote 4 /
/// transformNote 3 / correctNote 3；这 5 个键没有一个被声明成参数面板可配项
/// （makeXxxParam / registerParams 里 0 命中）⇒ 不会把用户配置值当成失败原因。
/// 前缀/后缀规则而非手工清单，同 CommunicationManager 的 "last" 前缀保留键判定（先例）。
///
/// 已知边界（不在本口径内，本轮不覆盖）：trainStatus / baselineStatus 这类「状态兼原因」
/// 的混合键——它们既被写也参与状态判断，按名字收进来会把状态位当原因推给面板。
inline bool isNodeReasonKey(const QString &key)
{
    return key == QLatin1String("lastError") || key.endsWith(QLatin1String("Note"));
}

/// 「当前结果」面板的单字段展示口径（对标 VM 4.4「模块结果」）。
///
/// VM 的结果区只列**结果字段**：配置参数、临时键都不出现在结果表里；字段顺序、名称、
/// 单位、精度以官方「模块结果」表为准（例：卡尺见 docs/VM4.4卡尺工具对齐规范.md §三）。
/// 算子通过 NodeBase::resultDisplayFields() 返回本列表，ResultTablePanel 按顺序渲染；
/// 未声明的键（除判红原因外）一律不显示。
struct NodeResultField
{
    enum Kind {
        Value,         ///< 模块级单值：数值按 decimals 格式化；bool 显示 true/false
        Status,        ///< 模块级状态：true=OK（绿）/ false=NG（红）
        ListItem,      ///< 该键是逗号分隔数组；第 i 项进「group%1」分组
        PolarityItem,  ///< 同 ListItem，元素为官方极性编号（1=从黑到白 / 2=从白到黑 / 3=任意）
        PointItem,     ///< 该键是 "col,row;col,row" 数组；元素渲染成「X=…, Y=…」
        PairLineItem,  ///< 该键是 "c1,r1,c2,r2,w;…" 数组；元素渲染成起点→终点+宽度
    };

    QString key;        ///< 参数表里的结果键
    QString label;      ///< 显示名（分组内为子项名）
    QString group;      ///< 分组标签，含 %1（从 0 起的序号）；空 = 模块级单值
    QString unit;       ///< 单位（空 = 不显示），渲染成「标签(单位)」
    int decimals = -1;  ///< 小数位；-1 = 原样/自动
    Kind kind = Value;
};

/// 模块级单值（数值/文本）
inline NodeResultField resultValue(const QString &key, const QString &label,
                                   const QString &unit = QString(), int decimals = -1)
{
    NodeResultField f;
    f.key = key; f.label = label; f.unit = unit; f.decimals = decimals;
    return f;
}

/// 模块状态（OK/NG）
inline NodeResultField resultStatus(const QString &key, const QString &label)
{
    NodeResultField f;
    f.key = key; f.label = label; f.kind = NodeResultField::Status;
    return f;
}

/// 逐结果分组字段（group 里的 %1 由面板替换成从 0 起的序号）
inline NodeResultField resultList(const QString &key, const QString &group,
                                  const QString &label, const QString &unit = QString(),
                                  int decimals = -1)
{
    NodeResultField f;
    f.key = key; f.group = group; f.label = label; f.unit = unit;
    f.decimals = decimals; f.kind = NodeResultField::ListItem;
    return f;
}

/// 逐结果极性（1=从黑到白 / 2=从白到黑 / 3=任意极性）
inline NodeResultField resultPolarity(const QString &key, const QString &group,
                                      const QString &label)
{
    NodeResultField f;
    f.key = key; f.group = group; f.label = label; f.kind = NodeResultField::PolarityItem;
    return f;
}

/// 逐结果边缘点（"col,row" 数组）
inline NodeResultField resultPoint(const QString &key, const QString &group,
                                   const QString &label, int decimals = 2)
{
    NodeResultField f;
    f.key = key; f.group = group; f.label = label; f.decimals = decimals;
    f.kind = NodeResultField::PointItem;
    return f;
}

/// 逐结果直线（"col1,row1,col2,row2,width" 数组，边对模式）
inline NodeResultField resultPairLine(const QString &key, const QString &group,
                                      const QString &label, int decimals = 2)
{
    NodeResultField f;
    f.key = key; f.group = group; f.label = label; f.decimals = decimals;
    f.kind = NodeResultField::PairLineItem;
    return f;
}
