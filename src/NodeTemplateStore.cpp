#include "NodeTemplateStore.h"

#include "NodeBase.h"
#include "SessionManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QStandardPaths>

namespace {

constexpr char kFileName[] = "node_templates.json";

/// 仅测试用：非空时覆盖存储路径
QString &storageOverride()
{
    static QString path;
    return path;
}

/// OP-083：模板库是 AppData 下的独立配置文件（不经方案保存闸），
/// 必须与配方库一样直接过写操作闸，堵住只读/出厂口令态下的替代写入入口。
bool templateWriteAllowed()
{
    SessionManager *sm = SessionManager::instance();
    return sm->writeGateRefusal().isEmpty() && (!sm->isLoggedIn() || sm->canEditScheme());
}

/// 模板记录里的字段名（集中定义，读写两侧不会写错）
constexpr char kFieldTemplates[] = "templates";
constexpr char kFieldTypeId[] = "typeId";
constexpr char kFieldType[] = "type";
constexpr char kFieldNodeName[] = "nodeName";
constexpr char kFieldNode[] = "node";

} // namespace

NodeTemplateStore &NodeTemplateStore::instance()
{
    static NodeTemplateStore store;
    return store;
}

QString NodeTemplateStore::storageFilePath()
{
    if (!storageOverride().isEmpty()) {
        return storageOverride();
    }
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) {
        dir = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    }
    return dir + QLatin1Char('/') + QLatin1String(kFileName);
}

void NodeTemplateStore::setStorageFilePathOverride(const QString &path)
{
    storageOverride() = path;
}

void NodeTemplateStore::load()
{
    // 每次读取都重新载入：文件很小，且这样连"用户手工编辑过 JSON"也能生效。
    QFile file(storageFilePath());
    if (!file.exists()) {
        m_templates = QJsonObject();
        return;   // 首次使用、没有文件属于正常状态
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return;   // OP-081：暂时打不开先保留上次已读内容，不装成空库
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return;   // OP-081：损坏内容不装成空库；保存覆盖前会另存 .corrupt 备份
    }
    m_templates = doc.object().value(QLatin1String(kFieldTemplates)).toObject();
}

bool NodeTemplateStore::save() const
{
    QJsonObject root;
    root.insert(QLatin1String(kFieldTemplates), m_templates);

    const QString path = storageFilePath();
    // OP-081：旧文件若已损坏/不可解析（或读不到），覆盖前先原样另存 .corrupt；
    // 连备份都失败则拒绝覆盖，避免一次保存销毁可人工恢复的旧数据。
    if (QFile::exists(path)) {
        QFile existing(path);
        const bool readable = existing.open(QIODevice::ReadOnly);
        const QJsonDocument old = readable ? QJsonDocument::fromJson(existing.readAll())
                                           : QJsonDocument();
        const bool validLibrary = old.isObject()
            && old.object().value(QLatin1String(kFieldTemplates)).isObject();
        if (!validLibrary) {
            const QString backupPath = path + QStringLiteral(".corrupt");
            if ((QFile::exists(backupPath) && !QFile::remove(backupPath))
                || !QFile::copy(path, backupPath)) {
                return false;
            }
        }
    }
    // 原子写（QSaveFile）：模板库是全局单文件，半份写入会让模板全丢
    QSaveFile file(path);
    // 目标目录可能还不存在（首次使用）——自己建，避免"保存失败但看不出原因"
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) {
        return false;
    }
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

QStringList NodeTemplateStore::names() const
{
    const_cast<NodeTemplateStore *>(this)->load();
    QStringList list = m_templates.keys();
    list.sort(Qt::CaseInsensitive);
    return list;
}

bool NodeTemplateStore::contains(const QString &name) const
{
    const_cast<NodeTemplateStore *>(this)->load();
    return m_templates.contains(name);
}

QJsonObject NodeTemplateStore::record(const QString &name) const
{
    const_cast<NodeTemplateStore *>(this)->load();
    return m_templates.value(name).toObject();
}

bool NodeTemplateStore::saveFromNode(const QString &name, NodeBase *node, QString *error)
{
    if (!templateWriteAllowed()) {
        if (error) *error = QStringLiteral("当前为只读/写保护状态，禁止保存算子模板");
        return false;
    }
    const QString key = name.trimmed();
    if (key.isEmpty()) {
        if (error) *error = QStringLiteral("模板名不能为空");
        return false;
    }
    if (!node) {
        if (error) *error = QStringLiteral("要保存的算子为空");
        return false;
    }

    // 先读盘再改：避免用陈旧的内存副本覆盖掉别的会话刚保存的模板
    load();

    // 与 FlowScene::duplicateNode 同一套取舍：
    //   moduleId —— 副本/模板实例保持自己的模块 ID，不继承来源；
    //   position —— 位置由插入时决定。
    QJsonObject nodeJson = node->toJson();
    nodeJson.remove(QStringLiteral("moduleId"));
    nodeJson.remove(QStringLiteral("position"));

    QJsonObject rec;
    rec.insert(QLatin1String(kFieldTypeId), node->property("vfpNodeTypeId").toString());
    rec.insert(QLatin1String(kFieldType), static_cast<int>(node->type()));
    rec.insert(QLatin1String(kFieldNodeName), node->name());
    rec.insert(QLatin1String(kFieldNode), nodeJson);
    const QJsonObject previous = m_templates;
    m_templates.insert(key, rec);

    if (!save()) {
        // OP-081：落盘失败必须回滚内存副本，否则文件暂不可读时 names() 会露出未落盘的幽灵模板。
        m_templates = previous;
        if (error) {
            *error = QStringLiteral("写入失败：%1（请检查目录权限）").arg(storageFilePath());
        }
        return false;
    }
    return true;
}

bool NodeTemplateStore::remove(const QString &name)
{
    if (!templateWriteAllowed())
        return false;
    load();
    // 注意：QJsonObject::remove 返回 void（不像 QHash 返回删除个数），
    // 所以"是否存在"必须自己先判断。
    if (!m_templates.contains(name)) {
        return false;
    }
    const QJsonObject previous = m_templates;
    m_templates.remove(name);
    if (!save()) {
        // OP-081：落盘失败回滚内存，避免临时读不到文件时列表把已删模板真的“消失”。
        m_templates = previous;
        return false;
    }
    return true;
}

QJsonObject NodeTemplateStore::nodeJson(const QString &name) const
{
    return record(name).value(QLatin1String(kFieldNode)).toObject();
}

QString NodeTemplateStore::typeIdOf(const QString &name) const
{
    return record(name).value(QLatin1String(kFieldTypeId)).toString();
}

int NodeTemplateStore::typeValueOf(const QString &name) const
{
    return record(name).value(QLatin1String(kFieldType)).toInt();
}

QString NodeTemplateStore::nodeNameOf(const QString &name) const
{
    return record(name).value(QLatin1String(kFieldNodeName)).toString();
}
