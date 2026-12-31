#pragma once

#include <QList>
#include <QString>

/// 方案自动切换表（WS-07，对齐 VM 4.4「方案设置 › 方案自动切换」）。
/// 配置保存在本机（QSettings 键 schemeSwitch/entries），不随方案走。
/// 收到通信字符串后由 GlobalTriggerManager 匹配并发出切换请求，MainWindow 走现有的事务式加载。
class SchemeSwitchTable
{
public:
    struct Entry {
        QString path;                ///< 方案文件路径
        QString passwordProtected;   ///< DPAPI 保护后的方案口令（空 = 未设置；不落明文）
        QString commString;          ///< 通信字符串：只允许数字、字母、汉字
        bool enabled = true;         ///< 是否启用
    };
    struct Config {
        QList<Entry> entries;
    };

    /// 写操作拒绝原因（OP-083）：写闸优先，其次已登录非 Engineer；空串 = 放行。
    static QString configWriteRefusalReason();
    /// 通信字符串规则：非空，只允许阿拉伯数字、英文字母与汉字（不支持符号与空白）。
    static bool isValidCommString(const QString &text);
    /// 校验整表：路径非空、字符串合法且互不重复；失败时 error 给出第一条原因。
    static bool validate(const Config &cfg, QString *error = nullptr);
    /// 读配置：缺键 = 空表；JSON 损坏或条目非法时给 error，并跳过非法条目（不静默当有效）。
    static Config loadConfig(QString *error = nullptr);
    /// 保存配置：校验失败拒绝保存并给 error（不写配置）。
    static bool saveConfig(const Config &cfg, QString *error = nullptr);
    /// 按收到的文本查找启用条目（精确匹配）；找不到返回 nullptr。
    static const Entry *findByCommString(const Config &cfg, const QString &text);
};
