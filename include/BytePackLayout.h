#pragma once

#include <QString>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QtGlobal>
#include <functional>

/// OP-010：字节组包的纯规则层。只依赖 QtCore 数据类型，不依赖通信节点、HALCON 或 GUI。
/// UI、工程加载与运行时 packData 共用这里的判定，避免三入口规则漂移。
namespace BytePack {

/// 与 CommunicationNodeBase::kMaxSendBytes 同源，由 wiring_checks 的成对检查固定。
constexpr qsizetype kMaxPacketBytes = 1024 * 1024;

/// 载入期诊断接收器：只在 ProjectManager 应用工程全局配置的临界区内设置，
/// 由 BytePackSendEvent::fromJson 逐条上报，随后转成 loadNote；作用域结束自动撤销。
using DiagnosticSink = std::function<void(int code, int fieldIndex)>;

inline DiagnosticSink &loadDiagnosticSink()
{
    static DiagnosticSink sink;
    return sink;
}

struct ScopedDiagnosticSink {
    explicit ScopedDiagnosticSink(DiagnosticSink fn)
        : previous(loadDiagnosticSink()) { loadDiagnosticSink() = std::move(fn); }
    ~ScopedDiagnosticSink() { loadDiagnosticSink() = previous; }   // 支持嵌套，不误清外层
    DiagnosticSink previous;
};

enum class ErrorCode : int {
    Ok = 0,
    NegativeOffset,
    NegativeLength,
    OffsetOverLimit,
    LengthOverLimit,
    UnknownDataType,
    FieldExceedsPacket,
    PacketOverLimit,
    ImplicitModeInNewConfig,
    IgnoredOffsetInSequentialMode,
    ShortWidthInNewConfig,
    WidthOverNaturalInNewConfig,
    OverlapInNewConfig,
    ModeTypeInvalid
};

struct Diagnostic {
    ErrorCode code = ErrorCode::Ok;
    int fieldIndex = -1;   ///< -1 表示整份布局错误
};

struct LayoutResult {
    bool ok = true;
    qsizetype packetExtent = 0;   ///< 高水位：按字段落位后的报文长度
    QList<Diagnostic> diagnostics;
};

enum class Policy { Legacy, Strict };

struct ValidateOptions {
    Policy policy = Policy::Legacy;
    qsizetype maxPacketBytes = kMaxPacketBytes;
};

/// 诊断的可读文案只在此处定义，UI 与日志复用，避免跨文件中文重复漂移。
inline QString diagnosticText(ErrorCode code)
{
    switch (code) {
    case ErrorCode::NegativeOffset: return QStringLiteral("偏移不能为负数");
    case ErrorCode::NegativeLength: return QStringLiteral("长度不能为负数");
    case ErrorCode::OffsetOverLimit: return QStringLiteral("偏移超出报文上限");
    case ErrorCode::LengthOverLimit: return QStringLiteral("长度超出报文上限");
    case ErrorCode::UnknownDataType: return QStringLiteral("字段类型未识别");
    case ErrorCode::FieldExceedsPacket: return QStringLiteral("字段定位或宽度使报文超限");
    case ErrorCode::PacketOverLimit: return QStringLiteral("报文总长超出上限");
    case ErrorCode::ImplicitModeInNewConfig: return QStringLiteral("新配置必须显式选择偏移模式");
    case ErrorCode::IgnoredOffsetInSequentialMode: return QStringLiteral("顺序模式下的偏移会被忽略，请改为绝对模式或清空偏移");
    case ErrorCode::ShortWidthInNewConfig: return QStringLiteral("提示：字段长度短于类型自然宽度，将只保留指定的低字节");
    case ErrorCode::WidthOverNaturalInNewConfig: return QStringLiteral("提示：字段长度宽于类型自然宽度，高位将按零补齐");
    case ErrorCode::OverlapInNewConfig: return QStringLiteral("新配置不允许字段区间重叠");
    case ErrorCode::ModeTypeInvalid: return QStringLiteral("偏移模式无效");
    case ErrorCode::Ok: break;
    }
    return QString();
}

/// 未知类型返回 0。byte=1 / int16,uint16=2 / int32,uint32,float=4。
inline int naturalWidth(const QString &dataType)
{
    if (dataType == QStringLiteral("byte")) return 1;
    if (dataType == QStringLiteral("int16") || dataType == QStringLiteral("uint16")) return 2;
    if (dataType == QStringLiteral("int32") || dataType == QStringLiteral("uint32")
        || dataType == QStringLiteral("float")) return 4;
    return 0;
}

/// 纯位置解析：length==0 取自然宽度；absoluteOffset 决定按 offset 还是高水位追加。
/// 先减后比，禁止 offset+width 溢出；未知类型或超上限返回 false。
inline bool resolvePosition(int offset, int length, const QString &dataType,
                            bool absoluteOffset, qsizetype currentSize,
                            qsizetype &position, qsizetype &width,
                            const ValidateOptions &opt)
{
    const int natural = naturalWidth(dataType);
    // 顺序模式下 offset 本就被忽略（旧语义），负 offset 不影响落位，不能因此拒绝整包；
    // 只有绝对定位才要求 offset 非负。长度负数始终非法。
    if (natural == 0 || length < 0 || (absoluteOffset && offset < 0))
        return false;
    const qsizetype candidateWidth = length > 0 ? qsizetype(length) : qsizetype(natural);
    const qsizetype candidatePosition = absoluteOffset ? qsizetype(offset) : currentSize;
    if (candidatePosition < 0 || candidatePosition > opt.maxPacketBytes
        || candidateWidth > opt.maxPacketBytes - candidatePosition)
        return false;
    position = candidatePosition;
    width = candidateWidth;
    return true;
}

/// 直接校验 JSON fields。Legacy 保留短宽度/超宽补零/重叠/旧模式推断（夹具冻结的旧语义）；
/// Strict 拒绝新配置里的隐式模式、被忽略的 offset、短/超自然宽度与重叠。
/// 两种 Policy 都硬拒绝负偏移、负长度、未知类型与超上限。
inline LayoutResult validateLayout(const QJsonArray &fields, const ValidateOptions &opt)
{
    LayoutResult result;
    QList<QPair<qsizetype, qsizetype>> occupied;
    for (int i = 0; i < fields.size(); ++i) {
        const QJsonObject obj = fields.at(i).toObject();
        const int offset = obj.value(QStringLiteral("offset")).toInt(0);
        const int length = obj.value(QStringLiteral("length")).toInt(2);
        const QString type = obj.value(QStringLiteral("dataType")).toString(QStringLiteral("int16"));
        const bool hasMode = obj.contains(QStringLiteral("absoluteOffset"));
        const bool absolute = obj.value(QStringLiteral("absoluteOffset")).toBool(
            obj.contains(QStringLiteral("offset")));

        auto fail = [&result, i](ErrorCode code) {
            result.ok = false;
            result.diagnostics.append(Diagnostic{code, i});
        };
        if (absolute && offset < 0) { fail(ErrorCode::NegativeOffset); continue; }
        if (length < 0) { fail(ErrorCode::NegativeLength); continue; }
        if (absolute && offset > opt.maxPacketBytes) { fail(ErrorCode::OffsetOverLimit); continue; }
        if (length > opt.maxPacketBytes) { fail(ErrorCode::LengthOverLimit); continue; }
        if (naturalWidth(type) == 0) { fail(ErrorCode::UnknownDataType); continue; }

        if (opt.policy == Policy::Strict) {
            if (!hasMode) fail(ErrorCode::ImplicitModeInNewConfig);
            if (!absolute && offset != 0) fail(ErrorCode::IgnoredOffsetInSequentialMode);
            // VM4.4 口径：长度是用户在字段表里显式给定的字节数，短于/宽于类型自然宽度
            // 都是显式的合法配置（低字节保留、高位补零），只记为提示，不构成错误。
            auto warn = [&result, i](ErrorCode code) {
                result.diagnostics.append(Diagnostic{code, i});
            };
            const int natural = naturalWidth(type);
            if (length > 0 && length < natural) warn(ErrorCode::ShortWidthInNewConfig);
            if (length > natural) warn(ErrorCode::WidthOverNaturalInNewConfig);
        }

        qsizetype pos = 0, width = 0;
        if (!resolvePosition(offset, length, type, absolute, result.packetExtent,
                             pos, width, opt)) {
            fail(ErrorCode::FieldExceedsPacket);
            continue;
        }
        if (opt.policy == Policy::Strict) {
            for (const auto &used : occupied) {
                if (pos < used.second && used.first < pos + width) {
                    fail(ErrorCode::OverlapInNewConfig);
                    break;
                }
            }
        }
        occupied.append(qMakePair(pos, pos + width));
        result.packetExtent = qMax(result.packetExtent, pos + width);
    }
    if (result.packetExtent > opt.maxPacketBytes)
        result.diagnostics.append(Diagnostic{ErrorCode::PacketOverLimit, -1});
    return result;
}

}   // namespace BytePack
