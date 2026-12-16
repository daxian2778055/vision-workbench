#pragma once

#include <QString>
#include <QVariant>
#include <QMetaType>
#include <QList>
#include <QStringList>
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>

/// 参数类型
enum class ParamType {
    Int,        /// 整数 (QSpinBox)
    Double,     /// 浮点 (QDoubleSpinBox)
    Bool,       /// 布尔 (QCheckBox)
    String,     /// 字符串 (QLineEdit)
    Enum,       /// 枚举 (QComboBox)；默认存 int 索引，配置 enumData 后存对应显式值
    FilePath,   /// 文件路径 (QLineEdit + 浏览按钮)
    Point,      /// 二维点 (x,y)
    Rect,       /// 矩形 (x,y,w,h)
    MultiLine,  /// 多行文本 (QPlainTextEdit)
    VariantList,/// 列表型（QVariantList/QJsonArray）：只校验顶层形态，元素原样保留
};

/// 参数描述：声明式定义算子的参数，用于自动生成参数面板
struct ParamSpec {
    QString name;             /// 参数名（驼峰，序列化键）
    ParamType type = ParamType::Double;
    QVariant defaultValue;    /// 默认值
    QVariant minValue;        /// 范围下界（Int/Double 用）
    QVariant maxValue;        /// 范围上界
    bool hasRange = false;
    QStringList enumValues;   /// Enum 的候选（显示文本）
    /// 可选：与 enumValues 等长的实际存储值。为空时沿用 int 索引；
    /// 非空时 QComboBox 的 itemData 与参数表均使用这里的值（如 "asc"/"desc"）。
    QList<QVariant> enumData;
    QString unit;             /// 单位（如 ms、px）
    QString label;            /// 显示标签（中文，缺省用 name）
    QString group;            /// 参数分组（面板内分组标题）
    QString tooltip;
};

using ParamSpecList = QList<ParamSpec>;

/// Enum 是否使用显式存储值；长度不完整的映射视为无效配置，退回索引语义，避免越界/错位。
inline bool enumUsesExplicitData(const ParamSpec &spec)
{
    return spec.type == ParamType::Enum && !spec.enumData.isEmpty()
        && spec.enumData.size() == spec.enumValues.size();
}

/// 把参数表中的值解析为候选索引。显式映射同时接受存储值和整数索引（兼容旧 UI/旧订阅）。
inline int enumIndexForValue(const ParamSpec &spec, const QVariant &value)
{
    if (!enumUsesExplicitData(spec)) {
        bool ok = false;
        const int index = value.toInt(&ok);
        return ok && index >= 0 && index < spec.enumValues.size() ? index : -1;
    }
    for (int i = 0; i < spec.enumData.size(); ++i) {
        if (spec.enumData.at(i) == value)
            return i;
        // 字符串形式的存储值也接受，兼容 QJsonValue 与 QVariant 的类型差异。
        if (spec.enumData.at(i).metaType().id() == QMetaType::QString
            && value.metaType().id() == QMetaType::QString
            && spec.enumData.at(i).toString() == value.toString())
            return i;
    }
    bool ok = false;
    const int index = value.toInt(&ok);
    return ok && index >= 0 && index < spec.enumData.size() ? index : -1;
}

/// 帮助/面板显示用索引：合法值走统一解析；无法识别的数字保留原索引，
/// 供面板按既有规则夹到首/末项，也供帮助显示“越界索引 N”。
inline int enumDisplayIndexForValue(const ParamSpec &spec, const QVariant &value)
{
    const int index = enumIndexForValue(spec, value);
    if (index >= 0)
        return index;
    return value.toInt();
}

/// 候选索引对应的实际存储值；无显式映射时就是索引本身。
inline QVariant enumValueAtIndex(const ParamSpec &spec, int index)
{
    if (index < 0 || index >= spec.enumValues.size())
        return {};
    return enumUsesExplicitData(spec) ? spec.enumData.at(index) : QVariant(index);
}

/// 列表型参数的顶层形态：只接受 QVariantList / QJsonArray。
/// 元素原样保留（含非法/缺失 index）；是否允许空列表由使用方在执行期判定。
inline bool isVariantListValue(const QVariant &value)
{
    const int typeId = value.metaType().id();
    return typeId == QMetaType::QVariantList || typeId == QMetaType::QJsonArray;
}

/// 形态转换：QJsonArray 转成同形的 QVariantList（元素仍为 QVariantMap/列表/标量）。
inline QVariantList variantListValue(const QVariant &value)
{
    if (value.metaType().id() == QMetaType::QJsonArray)
        return value.toJsonArray().toVariantList();
    return value.toList();
}

/// 帮助页/日志的只读展示文本：列表型输出紧凑 JSON（QVariant::toString() 对列表为空），
/// 其余类型沿用 QVariant::toString()，不改既有显示口径。
inline QString paramDisplayText(const QVariant &value)
{
    if (value.metaType().id() == QMetaType::QVariantList)
        return QString::fromUtf8(QJsonDocument(QJsonArray::fromVariantList(value.toList()))
                                     .toJson(QJsonDocument::Compact));
    if (value.metaType().id() == QMetaType::QJsonArray)
        return QString::fromUtf8(QJsonDocument(value.toJsonArray()).toJson(QJsonDocument::Compact));
    return value.toString();
}

inline QVariant normalizeParamValue(const ParamSpec &spec, const QVariant &value)
{
    auto invalidFallback = [&spec]() -> QVariant {
        if (!spec.defaultValue.isValid())
            return QVariant();
        switch (spec.type) {
        case ParamType::Int: {
            bool ok = false;
            spec.defaultValue.toInt(&ok);
            return ok ? spec.defaultValue : QVariant();
        }
        case ParamType::Double: {
            bool ok = false;
            const double fallback = spec.defaultValue.toDouble(&ok);
            return ok && std::isfinite(fallback) ? spec.defaultValue : QVariant();
        }
        case ParamType::Bool:
            return spec.defaultValue.metaType().id() == QMetaType::Bool
                ? spec.defaultValue : QVariant();
        case ParamType::Enum: {
            const int index = enumIndexForValue(spec, spec.defaultValue);
            return index >= 0 ? enumValueAtIndex(spec, index) : QVariant();
        }
        case ParamType::VariantList:
            return isVariantListValue(spec.defaultValue)
                ? QVariant(variantListValue(spec.defaultValue)) : QVariant();
        default:
            return spec.defaultValue;
        }
    };

    switch (spec.type) {
    case ParamType::Int: {
        bool ok = false;
        const int parsed = value.toInt(&ok);
        if (!ok)
            return invalidFallback();
        if (spec.hasRange) {
            bool minOk = false;
            bool maxOk = false;
            const int minimum = spec.minValue.toInt(&minOk);
            const int maximum = spec.maxValue.toInt(&maxOk);
            if (!minOk || !maxOk || minimum > maximum)
                return parsed;
            return QVariant(qBound(minimum, parsed, maximum));
        }
        return QVariant(parsed);
    }
    case ParamType::Double: {
        bool ok = false;
        const double parsed = value.toDouble(&ok);
        if (!ok || !std::isfinite(parsed))
            return invalidFallback();
        if (spec.hasRange) {
            bool minOk = false;
            bool maxOk = false;
            const double minimum = spec.minValue.toDouble(&minOk);
            const double maximum = spec.maxValue.toDouble(&maxOk);
            if (!minOk || !maxOk || !std::isfinite(minimum) || !std::isfinite(maximum)
                || minimum > maximum)
                return QVariant(parsed);
            return QVariant(qBound(minimum, parsed, maximum));
        }
        return QVariant(parsed);
    }
    case ParamType::Bool: {
        if (value.metaType().id() == QMetaType::Bool)
            return value;
        if (value.metaType().id() == QMetaType::QString) {
            const QString text = value.toString().trimmed().toLower();
            if (text == QStringLiteral("true") || text == QStringLiteral("1"))
                return true;
            if (text == QStringLiteral("false") || text == QStringLiteral("0"))
                return false;
            return invalidFallback();
        }
        bool ok = false;
        const double parsed = value.toDouble(&ok);
        if (!ok || !std::isfinite(parsed) || (parsed != 0.0 && parsed != 1.0))
            return invalidFallback();
        return parsed == 1.0;
    }
    case ParamType::Enum: {
        const int index = enumIndexForValue(spec, value);
        return index >= 0 ? enumValueAtIndex(spec, index) : invalidFallback();
    }
    case ParamType::String:
    case ParamType::FilePath:
    case ParamType::MultiLine:
        return value.toString();
    case ParamType::Point:
    case ParamType::Rect:
        return value;
    case ParamType::VariantList:
        // 只校验顶层形态；元素（含非法 index）原样保留，由执行期共享校验给出具体错误。
        return isVariantListValue(value) ? QVariant(variantListValue(value))
                                         : invalidFallback();
    }
    return value;
}

inline ParamSpec makeIntParam(const QString &name, int def, int minV, int maxV,
                              const QString &label, const QString &unit = QString())
{
    ParamSpec s;
    s.name = name; s.type = ParamType::Int; s.defaultValue = def;
    s.minValue = minV; s.maxValue = maxV; s.hasRange = true;
    s.label = label; s.unit = unit;
    return s;
}

inline ParamSpec makeDoubleParam(const QString &name, double def, double minV, double maxV,
                                 const QString &label, const QString &unit = QString())
{
    ParamSpec s;
    s.name = name; s.type = ParamType::Double; s.defaultValue = def;
    s.minValue = minV; s.maxValue = maxV; s.hasRange = true;
    s.label = label; s.unit = unit;
    return s;
}

inline ParamSpec makeBoolParam(const QString &name, bool def,
                               const QString &label)
{
    ParamSpec s;
    s.name = name; s.type = ParamType::Bool; s.defaultValue = def;
    s.label = label;
    return s;
}

inline ParamSpec makeStringParam(const QString &name, const QString &def,
                                 const QString &label)
{
    ParamSpec s;
    s.name = name; s.type = ParamType::String; s.defaultValue = def;
    s.label = label;
    return s;
}

/// 文件路径参数（自动面板生成 QLineEdit + 浏览按钮）
inline ParamSpec makeFilePathParam(const QString &name, const QString &def,
                                   const QString &label)
{
    ParamSpec s;
    s.name = name; s.type = ParamType::FilePath; s.defaultValue = def;
    s.label = label;
    return s;
}

inline ParamSpec makeEnumParam(const QString &name, int def,
                               const QStringList &values,
                               const QString &label)
{
    ParamSpec s;
    s.name = name; s.type = ParamType::Enum; s.defaultValue = def;
    s.enumValues = values; s.label = label;
    return s;
}

/// 带显式存储值的枚举；def 必须是 data 中的值（也允许旧 int 索引作为默认值）。
inline ParamSpec makeEnumDataParam(const QString &name, const QVariant &def,
                                   const QStringList &labels,
                                   const QList<QVariant> &data,
                                   const QString &label)
{
    ParamSpec s;
    s.name = name; s.type = ParamType::Enum; s.defaultValue = def;
    s.enumValues = labels; s.enumData = data; s.label = label;
    return s;
}

/// 列表型参数：元素原样保留；空列表也是合法形态，是否允许为空由执行期校验决定。
inline ParamSpec makeVariantListParam(const QString &name, const QVariantList &def,
                                      const QString &label)
{
    ParamSpec s;
    s.name = name; s.type = ParamType::VariantList; s.defaultValue = def;
    s.label = label;
    return s;
}
