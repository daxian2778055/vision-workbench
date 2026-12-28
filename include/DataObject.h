#pragma once

#include <QString>
#include <QVariant>
#include <QPointF>
#include <QVector>
#include <QPair>
#include <QSharedPointer>
#include <QMutex>
#include <QMutexLocker>
#include "ImageFrame.h"

/// 测量结果结构（供卡尺、距离、角度等测量算子输出）
struct MeasureResult {
    bool valid = false;           /// 是否测量成功
    double value = 0.0;           /// 主测量值
    QString valueName;            /// 测量值名称（如 "距离"、"角度"）
    QPointF point1;               /// 相关点 1
    QPointF point2;               /// 相关点 2
    QVector<double> extraValues;  /// 附加数值（如多条边）
    QString type;                 /// 结果类型描述
};
Q_DECLARE_METATYPE(MeasureResult)

/// 单个目标检测框（原图像素坐标：左上角 x,y + 宽高 w,h）
struct DetectionBox {
    int classId = -1;            /// 类别索引（-1 表示未分类）
    QString className;           /// 类别名（由 classes.txt 解析）
    double confidence = 0.0;     /// 置信度 [0,1]
    double x = 0.0, y = 0.0;     /// 左上角坐标
    double w = 0.0, h = 0.0;     /// 宽高
};
Q_DECLARE_METATYPE(DetectionBox)

/// 目标检测结果：若干检测框 + 原图尺寸
struct DetectionResult {
    QVector<DetectionBox> boxes;
    int imageWidth = 0;
    int imageHeight = 0;
};
Q_DECLARE_METATYPE(DetectionResult)

class DataObject
{
public:
    enum class DataType {
        Image,
        Region,
        XLD,
        Number,
        String,
        Array,
        Point,      /// 二维点（QPointF）
        Measure,    /// 测量结果（MeasureResult）
        Matrix,     /// 齐次变换矩阵（6 元仿射/9 元内参等数值元组）
        Bool,       /// 布尔
        Detections, /// 目标检测结果（DetectionResult）
        Unknown
    };

    DataObject();
    DataObject(DataType type, const QVariant &data);
    ~DataObject();

    DataType getType() const;
    QVariant getData() const;
    void setData(const QVariant &data);
    // 公开 setter 也必须走读写锁：执行线程算子（如 propagateData 打来源戳、节点复用输出对象）
    // 会在发布后仍写 m_type/m_data，而界面线程同时在读——无锁即为数据竞争（S8 旁路）。
    void setType(DataType t) { QMutexLocker lock(&m_mutex); m_type = t; }

    // 通用值设置方法（用于设置bool、int、double等简单类型）
    template<typename T>
    void setValue(const T &value) {
        QMutexLocker lock(&m_mutex);
        m_data = QVariant::fromValue(value);
        m_type = DataType::Number;
    }

    // 图像帧（ImageFrame 内部持有 cv::Mat，引用计数共享像素，无 HALCON 类型）
    // 返回帧与内部共享像素：调用方不得就地修改；需要独立工作副本请用 cloneMat()。
    ImageFrame getImage() const;
    void setImage(const ImageFrame &image);

    // 测量结果
    MeasureResult getMeasureResult() const;
    void setMeasureResult(const MeasureResult &r);

    // ---- 统一输出（B1）：同一对象可同时携带图像 + 测量结果 + 其它工具输出 ----
    /// 附加一路测量结果（不改变主类型，供"图像 + 结果"同端口输出用；可多路）
    void attachMeasureResult(const MeasureResult &r);
    /// 全部附加测量结果（按附加顺序；老对象无附加时由主值派生 0/1 项）
    QVector<MeasureResult> measureResults() const;
    /// 是否带测量结果（不看主类型）
    bool hasMeasureResult() const;
    /// 附加一路具名子结果（原多输出工具的第 2..N 个端口：二值图/XLD/区域/数值…）
    /// WS-21：子结果同样是已发布数据，只收只读句柄（发布后不可再改）。
    void attachResult(const QString &name, const QSharedPointer<const DataObject> &object);
    QVector<QPair<QString, QSharedPointer<const DataObject>>> attachedResults() const;
    QSharedPointer<const DataObject> attachedResult(const QString &name) const;
    /// 主值：Number/String/Bool/Array/Point/Matrix 直接取 m_data；Measure 取 value
    QVariant primaryValue() const;
    /// 主数值（数据类算子取数统一入口；Measure 走 value，无效测量 ok=false）
    double primaryNumber(bool *ok = nullptr) const;
    /// 主结果在原端口清单里的名字（聚合输出后运行界面按名取值的依据）
    void setPrimaryName(const QString &name);
    QString primaryName() const;

    // 目标检测结果
    DetectionResult getDetectionResult() const;
    void setDetectionResult(const DetectionResult &r);

    // 点
    QPointF getPoint() const;
    void setPoint(const QPointF &p);

    QString getTypeString() const;

private:
    /// 内部读写锁：DataObject 发布到输出端口**之后**仍可能被写
    /// （如 FlowExecutor::propagateData 打来源戳、节点复用输出对象），
    /// 而界面线程同时在读（结果面板/变量面板/预览）——无锁即为数据竞争。
    /// 递归锁：兼容历史上同一线程内的嵌套访问。
    mutable QRecursiveMutex m_mutex;

    DataType m_type;
    QVariant m_data;
    ImageFrame m_image; // 图像数据（cv::Mat 引用计数共享）
    QString m_sourceInfo; // 数据来源信息
    /// 附加测量结果（统一输出：主类型仍是图像/数值时结果不丢）
    QVector<MeasureResult> m_measureResults;
    /// 附加子结果（原多输出工具的第 2..N 个端口，按端口名索引）
    QVector<QPair<QString, QSharedPointer<const DataObject>>> m_attachedResults;
    /// 主结果名（"值"/"匹配结果"/"输出"…）
    QString m_primaryName;

public:
    QString sourceInfo() const;
    void setSourceInfo(const QString &sourceInfo);
};

/// 可写构造句柄：节点在发布前用它拼结果（setData/setImage/attachResult…）。
using DataObjectPtr = QSharedPointer<DataObject>;
/// WS-21：已发布数据的只读句柄。输出端口、执行器缓存、下游输入、界面读取面都只拿它，
/// 编译期不能调用任何 setter（要改只能新建对象，发布前写好来源信息与帧信息）。
using ConstDataObjectPtr = QSharedPointer<const DataObject>;
