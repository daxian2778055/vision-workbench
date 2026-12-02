#pragma once

#include <QString>
#include <QVariant>
#include <QMetaType>
#include <QList>
#include <QStringList>
#include <cmath>

/// 参数类型
enum class ParamType {
    Int,        /// 整数 (QSpinBox)
    Double,     /// 浮点 (QDoubleSpinBox)
    Bool,       /// 布尔 (QCheckBox)
    String,     /// 字符串 (QLineEdit)
    Enum,       /// 枚举 (QComboBox)，取值存为 int 索引
    FilePath,   /// 文件路径 (QLineEdit + 浏览按钮)
    Point,      /// 二维点 (x,y)
    Rect,       /// 矩形 (x,y,w,h)
    MultiLine,  /// 多行文本 (QPlainTextEdit)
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
    QString unit;             /// 单位（如 ms、px）
    QString label;            /// 显示标签（中文，缺省用 name）
    QString group;            /// 参数分组（面板内分组标题）
    QString tooltip;
};

using ParamSpecList = QList<ParamSpec>;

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
            bool ok = false;
            const int index = spec.defaultValue.toInt(&ok);
            return ok && index >= 0 && index < spec.enumValues.size()
                ? spec.defaultValue : QVariant();
        }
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
        bool ok = false;
        const int index = value.toInt(&ok);
        return ok && index >= 0 && index < spec.enumValues.size()
            ? QVariant(index) : invalidFallback();
    }
    case ParamType::String:
    case ParamType::FilePath:
    case ParamType::MultiLine:
        return value.toString();
    case ParamType::Point:
    case ParamType::Rect:
        return value;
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
