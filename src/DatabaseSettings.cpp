#include "DatabaseSettings.h"

#include <QMetaType>
#include <QSettings>
#include <QVariant>

namespace {
const QString kRetainDaysKey = QStringLiteral("database/retainDays");

bool parseRetainDays(const QVariant &value, int *out)
{
    if (!value.isValid() || value.isNull() || !out)
        return false;
    bool ok = false;
    qlonglong number = 0;
    switch (value.typeId()) {
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
        number = value.toLongLong(&ok);
        break;
    case QMetaType::QString: {
        const QString text = value.toString().trimmed();
        number = text.toLongLong(&ok);
        break;
    }
    default:
        return false;
    }
    if (!ok || number < DatabaseSettings::kMinRetainDays
        || number > DatabaseSettings::kMaxRetainDays)
        return false;
    *out = static_cast<int>(number);
    return true;
}
} // namespace

bool DatabaseSettings::isValidRetainDays(int days)
{
    return days >= kMinRetainDays && days <= kMaxRetainDays;
}

DatabaseSettings::LoadResult DatabaseSettings::loadRetainDays()
{
    LoadResult result;
    QSettings settings;
    if (!settings.contains(kRetainDaysKey))
        return result;
    const QVariant raw = settings.value(kRetainDaysKey);
    int days = 0;
    if (!parseRetainDays(raw, &days)) {
        result.error = QStringLiteral("数据库保留天数配置无效（%1），须为 %2–%3 的整数，已按默认 %4 天执行")
                           .arg(raw.toString())
                           .arg(kMinRetainDays)
                           .arg(kMaxRetainDays)
                           .arg(kDefaultRetainDays);
        return result;
    }
    result.retainDays = days;
    return result;
}

bool DatabaseSettings::saveRetainDays(int days, QString *error)
{
    if (!isValidRetainDays(days)) {
        if (error)
            *error = QStringLiteral("数据库保留天数越界（%1）：须为 %2–%3 的整数，未保存")
                         .arg(days)
                         .arg(kMinRetainDays)
                         .arg(kMaxRetainDays);
        return false;
    }
    QSettings settings;
    settings.setValue(kRetainDaysKey, days);
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("数据库保留天数写入本机配置失败");
        return false;
    }
    if (error)
        error->clear();
    return true;
}
