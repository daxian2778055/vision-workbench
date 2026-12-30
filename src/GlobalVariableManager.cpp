#include "GlobalVariableManager.h"
#include <QMutexLocker>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSet>
#include <QFile>
#include <QSaveFile>
#include <QDebug>
#include "AppLog.h"
#include "SessionManager.h"

GlobalVariableManager::GlobalVariableManager(QObject *parent)
    : QObject(parent)
{}

GlobalVariableManager::~GlobalVariableManager()
{}

GlobalVariableManager *GlobalVariableManager::instance()
{
    // C++11 静态局部变量：线程安全的懒汉单例
    static GlobalVariableManager inst;
    return &inst;
}

QString GlobalVariableManager::configWriteRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改全局变量（需要工程师或以上角色）");
    return QString();
}

bool GlobalVariableManager::addVariable(const QString &name, VariableType type, const QVariant &value, const QString &description)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "Global variable add refused by write gate or role:" << name;
        return false;
    }
    QMutexLocker lock(&m_mutex);
    if (m_variables.contains(name)) {
        VFP_DEBUG << "Variable" << name << "already exists";
        return false;
    }

    Variable var;
    var.name = name;
    var.type = type;
    var.value = value;
    var.description = description;

    m_variables[name] = var;
    VFP_DEBUG << "Added variable" << name << "with type" << type << "and value" << value;
    return true;
}

bool GlobalVariableManager::removeVariable(const QString &name)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "Global variable remove refused by write gate or role:" << name;
        return false;
    }
    QMutexLocker lock(&m_mutex);
    if (!m_variables.contains(name)) {
        VFP_DEBUG << "Variable" << name << "does not exist";
        return false;
    }

    m_variables.remove(name);
    VFP_DEBUG << "Removed variable" << name;
    return true;
}

QVariant GlobalVariableManager::getVariable(const QString &name) const
{
    QMutexLocker lock(&m_mutex);
    if (!m_variables.contains(name)) {
        VFP_DEBUG << "Variable" << name << "does not exist";
        return QVariant();
    }

    return m_variables[name].value;
}

bool GlobalVariableManager::setVariable(const QString &name, const QVariant &value)
{
    QVariant newValue = value;
    {
        QMutexLocker lock(&m_mutex);
        if (!m_variables.contains(name)) {
            VFP_DEBUG << "Variable" << name << "does not exist";
            return false;
        }

        Variable &var = m_variables[name];
        var.value = newValue;
    }
    VFP_DEBUG << "Updated variable" << name << "to" << newValue;

    // emit 放在锁外：信号槽可能是同步调用，重入 getVariable 会死锁
    emit variableChanged(name, newValue);
    return true;
}

QMap<QString, GlobalVariableManager::Variable> GlobalVariableManager::variables() const
{
    QMutexLocker lock(&m_mutex);
    return m_variables;
}

bool GlobalVariableManager::variableExists(const QString &name) const
{
    QMutexLocker lock(&m_mutex);
    return m_variables.contains(name);
}

GlobalVariableManager::VariableType GlobalVariableManager::getVariableType(const QString &name) const
{
    QMutexLocker lock(&m_mutex);
    if (!m_variables.contains(name)) {
        VFP_DEBUG << "Variable" << name << "does not exist";
        return IntType;
    }

    return m_variables[name].type;
}

QJsonObject GlobalVariableManager::toJson() const
{
    QMutexLocker lock(&m_mutex);
    QJsonObject root;
    QJsonArray variablesArray;
    for (auto it = m_variables.constBegin(); it != m_variables.constEnd(); ++it) {
        const Variable &var = it.value();
        QJsonObject varObj;
        varObj["name"] = var.name;
        varObj["type"] = var.type;
        varObj["value"] = QJsonValue::fromVariant(var.value);
        varObj["description"] = var.description;
        variablesArray.append(varObj);
    }
    root["variables"] = variablesArray;
    return root;
}

void GlobalVariableManager::fromJson(const QJsonObject &json)
{
    {
        QMutexLocker lock(&m_mutex);
        QJsonArray variablesArray = json["variables"].toArray();
        m_variables.clear();
        for (const QJsonValue &value : variablesArray) {
            if (value.isObject()) {
                QJsonObject varObj = value.toObject();
                Variable var;
                var.name = varObj["name"].toString();
                if (var.name.isEmpty())
                    continue;   // 防御：空名条目不得进表（载入入口已拒载）
                var.type = static_cast<VariableType>(varObj["type"].toInt());
                var.value = varObj["value"].toVariant();
                var.description = varObj["description"].toString();
                m_variables[var.name] = var;
            }
        }
    }
    emit variableChanged(QString(), QVariant());
}

bool GlobalVariableManager::saveToFile(const QString &fileName) const
{
    // OP-083：全局配置落盘同样受写闸与角色闸约束，菜单禁用不能替代入口自守。
    SessionManager *session = SessionManager::instance();
    if (!session->writeGateRefusal().isEmpty()
        || (session->isLoggedIn() && !session->canEditScheme())) {
        VFP_DEBUG << "全局变量表保存被写操作闸或角色权限拒绝:" << fileName;
        return false;
    }
    QJsonDocument doc(toJson());
    // OP-081：旧变量表若已损坏/不可解析，覆盖前先原样另存 .corrupt；备份失败拒绝覆盖。
    if (QFile::exists(fileName)) {
        QFile existing(fileName);
        const bool readable = existing.open(QIODevice::ReadOnly);
        const QJsonDocument old = readable ? QJsonDocument::fromJson(existing.readAll())
                                           : QJsonDocument();
        const bool validLibrary = old.isObject()
            && old.object().value(QStringLiteral("variables")).isArray();
        if (!validLibrary) {
            const QString backupPath = fileName + QStringLiteral(".corrupt");
            if ((QFile::exists(backupPath) && !QFile::remove(backupPath))
                || !QFile::copy(fileName, backupPath)) {
                VFP_DEBUG << "Failed to back up corrupt global variables before overwrite:" << fileName;
                return false;
            }
        }
    }
    // 原子写（QSaveFile）：全局变量表是跨方案共享的单文件，写坏即全部变量丢失
    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly)) {
        VFP_DEBUG << "Failed to open file" << fileName << "for writing";
        return false;
    }

    const QByteArray payload = doc.toJson();
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        VFP_DEBUG << "Failed to write global variables (incomplete)" << fileName;
        return false;
    }
    if (!file.commit()) {
        VFP_DEBUG << "Failed to commit global variables" << fileName;
        return false;
    }
    VFP_DEBUG << "Saved global variables to" << fileName;
    return true;
}

bool GlobalVariableManager::loadFromFile(const QString &fileName)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "Global variable load refused by write gate or role:" << fileName;
        return false;
    }
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        VFP_DEBUG << "Failed to open file" << fileName << "for reading";
        return false;
    }

    QByteArray data = file.readAll();
    file.close();

    QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) {
        VFP_DEBUG << "Invalid JSON format in file" << fileName;
        return false;
    }
    // OP-081：结构不符的对象（如 {} 或缺少 variables 数组）此前会进 fromJson 清空
    // 全部全局变量还返回成功；先校验顶层数组键，拒载且不动现有内存状态。
    if (!doc.object().value(QStringLiteral("variables")).isArray()) {
        VFP_DEBUG << "Wrong schema in global variables file" << fileName;
        return false;
    }
    // 条目级：非对象/缺 name/重名的条目会被 fromJson 跳过或后者覆盖前者，属于损坏载荷。
    QSet<QString> seenNames;
    for (const QJsonValue &value : doc.object().value(QStringLiteral("variables")).toArray()) {
        if (!value.isObject()) {
            VFP_DEBUG << "Invalid variable entry in file" << fileName;
            return false;
        }
        const QJsonObject varObj = value.toObject();
        const QString name = varObj.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) {
            VFP_DEBUG << "Invalid variable entry in file" << fileName;
            return false;
        }
        if (seenNames.contains(name)) {
            VFP_DEBUG << "Duplicate variable name in file" << fileName << name;
            return false;
        }
        seenNames.insert(name);
        const int type = varObj.value(QStringLiteral("type")).toInt(-1);
        if (type < int(IntType) || type > int(StringType)) {
            VFP_DEBUG << "Invalid variable type in file" << fileName << type;
            return false;
        }
    }

    fromJson(doc.object());

    VFP_DEBUG << "Loaded" << variables().size() << "global variables from" << fileName;   // AH8n：走加锁快照
    return true;
}