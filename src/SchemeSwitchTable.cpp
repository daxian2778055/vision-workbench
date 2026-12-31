#include "SchemeSwitchTable.h"
#include "SessionManager.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSettings>
#include <QStringList>

namespace {
const QString kEntriesKey = QStringLiteral("schemeSwitch/entries");

QString entryLabel(int index)
{
    return QStringLiteral("第 %1 条").arg(index + 1);
}
} // namespace

QString SchemeSwitchTable::configWriteRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改方案自动切换配置（需要工程师或以上角色）");
    return QString();
}

bool SchemeSwitchTable::isValidCommString(const QString &text)
{
    if (text.isEmpty())
        return false;
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        const bool asciiDigit = (u >= '0' && u <= '9');
        const bool asciiLetter = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z');
        const bool cjk = (u >= 0x4E00 && u <= 0x9FFF);
        if (!asciiDigit && !asciiLetter && !cjk)
            return false;
    }
    return true;
}

bool SchemeSwitchTable::validate(const Config &cfg, QString *error)
{
    QHash<QString, int> seen;
    for (int i = 0; i < cfg.entries.size(); ++i) {
        const Entry &e = cfg.entries.at(i);
        if (e.path.trimmed().isEmpty()) {
            if (error)
                *error = QStringLiteral("%1：方案路径为空").arg(entryLabel(i));
            return false;
        }
        if (e.commString.isEmpty()) {
            if (error)
                *error = QStringLiteral("%1：通信字符串为空").arg(entryLabel(i));
            return false;
        }
        if (!isValidCommString(e.commString)) {
            if (error)
                *error = QStringLiteral("%1：通信字符串「%2」含不支持的字符（只允许数字、字母、汉字）")
                             .arg(entryLabel(i), e.commString);
            return false;
        }
        const auto it = seen.constFind(e.commString);
        if (it != seen.constEnd()) {
            if (error)
                *error = QStringLiteral("%1：通信字符串「%2」与%3重复")
                             .arg(entryLabel(i), e.commString, entryLabel(it.value()));
            return false;
        }
        seen.insert(e.commString, i);
    }
    if (error)
        error->clear();
    return true;
}

SchemeSwitchTable::Config SchemeSwitchTable::loadConfig(QString *error)
{
    Config cfg;
    if (error)
        error->clear();
    QSettings settings;
    if (!settings.contains(kEntriesKey))
        return cfg;
    const QByteArray raw = settings.value(kEntriesKey).toString().toUtf8();
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
        if (error)
            *error = QStringLiteral("方案自动切换配置损坏（不是有效的 JSON 数组），已忽略");
        return cfg;
    }
    QStringList problems;
    QHash<QString, int> seen;
    const QJsonArray array = doc.array();
    for (int i = 0; i < array.size(); ++i) {
        const QJsonValue value = array.at(i);
        if (!value.isObject()) {
            problems << QStringLiteral("%1不是对象，已忽略").arg(entryLabel(i));
            continue;
        }
        const QJsonObject obj = value.toObject();
        Entry e;
        e.path = obj.value(QStringLiteral("path")).toString().trimmed();
        e.passwordProtected = obj.value(QStringLiteral("password")).toString();
        e.commString = obj.value(QStringLiteral("commString")).toString();
        e.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        if (e.path.isEmpty()) {
            problems << QStringLiteral("%1方案路径为空，已忽略").arg(entryLabel(i));
            continue;
        }
        if (!isValidCommString(e.commString)) {
            problems << QStringLiteral("%1通信字符串「%2」不合法，已忽略")
                            .arg(entryLabel(i), e.commString);
            continue;
        }
        if (seen.contains(e.commString)) {
            problems << QStringLiteral("%1通信字符串「%2」与%3重复，已忽略")
                            .arg(entryLabel(i), e.commString, entryLabel(seen.value(e.commString)));
            continue;
        }
        seen.insert(e.commString, i);
        cfg.entries.append(e);
    }
    if (!problems.isEmpty() && error)
        *error = problems.join(QStringLiteral("；"));
    return cfg;
}

bool SchemeSwitchTable::saveConfig(const Config &cfg, QString *error)
{
    const QString refusal = configWriteRefusalReason();
    if (!refusal.isEmpty()) {
        if (error)
            *error = refusal;
        return false;
    }
    if (!validate(cfg, error))
        return false;
    QJsonArray array;
    for (const Entry &e : cfg.entries) {
        QJsonObject obj;
        obj.insert(QStringLiteral("path"), e.path);
        obj.insert(QStringLiteral("password"), e.passwordProtected);
        obj.insert(QStringLiteral("commString"), e.commString);
        obj.insert(QStringLiteral("enabled"), e.enabled);
        array.append(obj);
    }
    QSettings settings;
    settings.setValue(kEntriesKey,
                      QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("方案自动切换配置写入本机配置失败");
        return false;
    }
    if (error)
        error->clear();
    return true;
}

const SchemeSwitchTable::Entry *SchemeSwitchTable::findByCommString(const Config &cfg,
                                                                    const QString &text)
{
    if (text.isEmpty())
        return nullptr;
    for (const Entry &e : cfg.entries) {
        if (e.enabled && e.commString == text)
            return &e;
    }
    return nullptr;
}
