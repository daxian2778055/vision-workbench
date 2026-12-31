#pragma once

#include <QString>

/// 数据库历史数据保留设置（WS-12，OP-072）。
/// 保留天数从写死的 30 天改为软件设置（本机 QSettings，键 database/retainDays），默认仍为 30 天。
/// 越界值拒绝保存；读取到非法值时不静默改写配置，返回默认 30 天并给出原因（由界面/日志显示）。
class DatabaseSettings
{
public:
    static constexpr int kDefaultRetainDays = 30;
    static constexpr int kMinRetainDays = 1;
    static constexpr int kMaxRetainDays = 3650;

    struct LoadResult {
        int retainDays = kDefaultRetainDays;
        QString error;   ///< 空 = 配置有效或未设置（取默认）
        bool valid() const { return error.isEmpty(); }
    };

    /// 写操作拒绝原因（OP-083）：写闸优先，其次已登录非 Engineer；空串 = 放行。
    static QString configWriteRefusalReason();
    /// 读保留天数：缺键取默认 30；存在但非整数/越界 → 返回默认并给 error（不静默改写配置）。
    static LoadResult loadRetainDays();
    /// 保存保留天数：越界或非整数拒绝并给 error，不写配置；成功返回 true。
    static bool saveRetainDays(int days, QString *error = nullptr);
    /// 校验值是否在允许范围内（供界面/测试共用）
    static bool isValidRetainDays(int days);
};
