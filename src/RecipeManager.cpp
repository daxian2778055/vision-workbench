#include "RecipeManager.h"
#include "FlowScene.h"
#include "NodeBase.h"
#include "AppLog.h"
#include "SessionManager.h"
#include <QFile>
#include <QSaveFile>
#include <QDir>
#include <QHash>
#include <QSet>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QStandardPaths>
#include <QDateTime>
#include <algorithm>

RecipeManager *RecipeManager::instance()
{
    // AH8i：原函数内静态对象会在进程退出时析构，析构里 saveToStorage() 又要访问
    // SessionManager 静态单例；跨 TU 析构顺序未定 = UAF。与其它管理器一致改为常驻分配。
    static RecipeManager *s_instance = new RecipeManager();
    return s_instance;
}

RecipeManager::RecipeManager(QObject *parent)
    : QObject(parent)
{
    loadFromStorage();
}

RecipeManager::~RecipeManager()
{
    saveToStorage();
}

QString RecipeManager::configWriteRefusalReason()
{
    SessionManager *sm = SessionManager::instance();
    if (const QString refusal = sm->writeGateRefusal(); !refusal.isEmpty())
        return refusal;
    if (sm->isLoggedIn() && !sm->canEditScheme())
        return QStringLiteral("当前角色无权修改配方（需要工程师或以上角色）");
    return QString();
}

namespace {

/// 配方库写入/导入的 fail-closed 判据：写闸开着一律拒绝；已登录会话需 Engineer 以上。
/// 无会话（单测夹具）放行，不改变既有纯逻辑用例。
bool recipeWriteAllowed()
{
    return RecipeManager::configWriteRefusalReason().isEmpty();
}

/// 仅测试用：非空时覆盖存储路径（见头文件说明）。
/// storagePath() 在每次读/写时现算，所以"写之前设置"就能生效。
QString &storageOverride()
{
    static QString path;
    return path;
}

} // namespace

void RecipeManager::setStoragePathOverride(const QString &path)
{
    storageOverride() = path;
}

QString RecipeManager::storagePath() const
{
    if (!storageOverride().isEmpty()) {
        return storageOverride();
    }
    QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir dir(dataDir);
    if (!dir.exists()) dir.mkpath(QStringLiteral("."));
    return dir.filePath(QStringLiteral("recipes.json"));
}

void RecipeManager::loadFromStorage()
{
    QString path = storagePath();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        VFP_DEBUG << "No recipe storage found at:" << path;
        return;
    }

    QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();

    if (!doc.isObject()) return;

    QJsonObject root = doc.object();
    QJsonArray recipes = root[QStringLiteral("recipes")].toArray();

    for (const QJsonValue &val : recipes) {
        QJsonObject obj = val.toObject();
        Recipe r;
        r.name = obj[QStringLiteral("name")].toString();
        r.description = obj[QStringLiteral("description")].toString();
        r.createdAt = QDateTime::fromString(obj[QStringLiteral("createdAt")].toString(), Qt::ISODate);
        r.modifiedAt = QDateTime::fromString(obj[QStringLiteral("modifiedAt")].toString(), Qt::ISODate);

        QJsonObject params = obj[QStringLiteral("parameters")].toObject();
        for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
            r.parameters[it.key()] = it.value().toVariant();
        }

        m_recipes[r.name] = r;
    }

    VFP_DEBUG << "Loaded" << m_recipes.size() << "recipes from storage";
}

bool RecipeManager::saveToStorage()
{
    QString path = storagePath();
    // OP-081：旧配方库若已损坏/不可解析，覆盖前先原样另存 .corrupt；
    // 备份失败则拒绝覆盖，避免一次保存销毁可人工恢复的旧数据。
    if (QFile::exists(path)) {
        QFile existing(path);
        const bool readable = existing.open(QIODevice::ReadOnly);
        const QJsonDocument old = readable ? QJsonDocument::fromJson(existing.readAll())
                                           : QJsonDocument();
        const bool validLibrary = old.isObject()
            && old.object().value(QStringLiteral("recipes")).isArray();
        if (!validLibrary) {
            const QString backupPath = path + QStringLiteral(".corrupt");
            if ((QFile::exists(backupPath) && !QFile::remove(backupPath))
                || !QFile::copy(path, backupPath)) {
                VFP_DEBUG << "Failed to back up corrupt recipe storage before overwrite:" << path;
                return false;
            }
        }
    }
    // 原子写（QSaveFile）：配方库是共享单文件，写坏即全部配方丢失
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        VFP_DEBUG << "Failed to write recipe storage:" << path;
        return false;
    }

    QJsonObject root;
    QJsonArray recipes;

    for (auto it = m_recipes.constBegin(); it != m_recipes.constEnd(); ++it) {
        const Recipe &r = it.value();
        QJsonObject obj;
        obj[QStringLiteral("name")] = r.name;
        obj[QStringLiteral("description")] = r.description;
        obj[QStringLiteral("createdAt")] = r.createdAt.toString(Qt::ISODate);
        obj[QStringLiteral("modifiedAt")] = r.modifiedAt.toString(Qt::ISODate);

        QJsonObject params;
        for (auto pit = r.parameters.constBegin(); pit != r.parameters.constEnd(); ++pit) {
            params[pit.key()] = QJsonValue::fromVariant(pit.value());
        }
        obj[QStringLiteral("parameters")] = params;

        recipes.append(obj);
    }

    root[QStringLiteral("recipes")] = recipes;
    const QByteArray payload = QJsonDocument(root).toJson();
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        VFP_DEBUG << "Failed to write recipe storage (incomplete):" << path;
        return false;
    }
    if (!file.commit()) {
        VFP_DEBUG << "Failed to commit recipe storage:" << path;
        return false;
    }
    return true;
}

QStringList RecipeManager::recipeNames() const
{
    return m_recipes.keys();
}

Recipe RecipeManager::recipe(const QString &name) const
{
    return m_recipes.value(name);
}

namespace {

/// 配方里的算子键：用**名称**而不是 moduleId。
/// moduleId 会随工程/流程重建而变，换个工程就一个都匹配不上（这就是"加载失败"的根因）；
/// 名称是用户在界面上看到、也随时可改的东西，跨工程仍然有意义。
/// 同名算子（例如两个「卡尺测量」）按屏幕顺序编号：第 1 个用原名，之后是 name#2、name#3…
QString nodeKey(const QString &name, int sameNameIndex)
{
    return sameNameIndex <= 0 ? name
                              : QStringLiteral("%1#%2").arg(name).arg(sameNameIndex + 1);
}

/// 屏幕顺序（上→下、左→右）：同名算子的编号必须确定且可复现，
/// 否则同一份配方每次加载可能落到不同的算子上。
void sortByScreenOrder(QList<NodeBase *> &nodes)
{
    std::sort(nodes.begin(), nodes.end(), [](NodeBase *a, NodeBase *b) {
        if (!a || !b) return a != nullptr;   // 空指针排到最后
        const QPointF pa = a->position();
        const QPointF pb = b->position();
        // 先量化到 0.5 行的桶再比 x：原「y 差 ≤0.5 就比 x」不传递
        //（A<B、B<C、C<A 可同时成立），std::sort 传非严格弱序比较器是 UB。
        const int ya = qRound(pa.y() / 0.5);
        const int yb = qRound(pb.y() / 0.5);
        if (ya != yb) return ya < yb;
        return pa.x() < pb.x();
    });
}

} // namespace

bool RecipeManager::saveRecipe(const QString &name, const QString &description, FlowScene *scene)
{
    if (!recipeWriteAllowed()) return false;
    if (name.isEmpty() || !scene) return false;

    Recipe r;
    r.name = name;
    r.description = description;
    r.createdAt = m_recipes.contains(name) ? m_recipes[name].createdAt : QDateTime::currentDateTime();
    r.modifiedAt = QDateTime::currentDateTime();
    r.parameters.clear();   // 同名覆盖：清掉上一次的键，避免残留

    QList<NodeBase *> sceneNodes = scene->nodes();
    sortByScreenOrder(sceneNodes);

    QHash<QString, int> sameNameCount;
    for (NodeBase *node : sceneNodes) {
        if (!node) continue;

        const QByteArray blob = QJsonDocument(node->toJson()).toJson(QJsonDocument::Compact);
        const QString typeId = node->property("vfpNodeTypeId").toString();

        // 主键：名称（同名加 #n）。无名算子只写兼容键，不参与名称匹配。
        if (!node->name().isEmpty()) {
            const int idx = sameNameCount.value(node->name(), 0);
            sameNameCount[node->name()] = idx + 1;

            const QString key = nodeKey(node->name(), idx);
            r.parameters[key] = blob;
            r.parameters[key + QStringLiteral("_type")] = node->fullName();
            r.parameters[key + QStringLiteral("_typeid")] = typeId;
        }

        // 兼容键：保留 moduleId 索引，旧版本仍能读这份配方
        const QString legacy = QString::number(node->moduleId());
        r.parameters[legacy] = blob;
        r.parameters[legacy + QStringLiteral("_type")] = node->fullName();
    }

    // OP-081/OP-072：落盘失败不得假报成功，也不能留下“内存已改、磁盘没改”的分叉。
    const bool hadOld = m_recipes.contains(name);
    const Recipe old = hadOld ? m_recipes.value(name) : Recipe();
    m_recipes[name] = r;
    if (!saveToStorage()) {
        if (hadOld) m_recipes[name] = old;
        else m_recipes.remove(name);
        VFP_DEBUG << "保存配方落盘失败，已回滚内存变更:" << name;
        return false;
    }
    emit recipeListChanged();
    return true;
}

bool RecipeManager::loadRecipe(const QString &name, FlowScene *scene, QStringList *mismatches,
                               LoadMode mode)
{
    if (mismatches)
        mismatches->clear();
    // OP-083：加载配方会写回节点参数（配置变更），必须与保存/删除/导入同过写权限闸。
    if (!recipeWriteAllowed()) return false;
    if (!m_recipes.contains(name) || !scene) return false;

    const Recipe &r = m_recipes[name];

    // 匹配顺序：① 算子名（同名按屏幕顺序编号）→ ② 退回 moduleId（读旧版本存的配方）
    QList<NodeBase *> sceneNodes = scene->nodes();
    sortByScreenOrder(sceneNodes);

    // moduleId 兼容键与名称键是同一算子的两份索引（内容逐字相同），据此找回它的名称键
    const QString typeIdSuffix = QStringLiteral("_typeid");
    const auto ownerOfLegacyKey = [&r, &typeIdSuffix](const QString &legacy) {
        const QVariant blob = r.parameters.value(legacy);
        for (auto it = r.parameters.constBegin(); it != r.parameters.constEnd(); ++it) {
            if (!it.key().endsWith(typeIdSuffix)) continue;
            const QString nameKey = it.key().chopped(typeIdSuffix.size());
            if (nameKey != legacy && r.parameters.value(nameKey) == blob)
                return nameKey;
        }
        return QString();   // 旧版配方只有 moduleId 键
    };
    QSet<QString> sceneNameKeys;
    {
        QHash<QString, int> counts;
        for (NodeBase *node : sceneNodes)
            if (node && !node->name().isEmpty())
                sceneNameKeys.insert(nodeKey(node->name(), counts[node->name()]++));
    }

    QHash<QString, int> sameNameCount;
    int skippedByType = 0;
    QStringList problems;
    QSet<QString> handledKeys;   // 已套用或已报过问题的配方名称键
    // 先校验、后写回：AllOrNothing 模式下任一差异都不得改动任何节点（WS-02b）
    QList<QPair<NodeBase *, QJsonObject>> pending;
    for (NodeBase *node : sceneNodes) {
        if (!node) continue;

        // 类型校验只看**名称匹配**的结果（也就是"同名的配方项"），不受 moduleId 兼容键影响：
        // 因为所有节点的 moduleId 都不同（静态自增），moduleId 兼容键本意是"读旧版本配方"，
        // 若它先命中就会落到别处，使同名的类型校验永远没机会触发——这会让同名不同实现的
        // 危险写回被放行。所以这里只在"名称命中且类型不符"时跳过。
        QString nameKey;
        if (!node->name().isEmpty()) {
            const int idx = sameNameCount.value(node->name(), 0);
            sameNameCount[node->name()] = idx + 1;
            nameKey = nodeKey(node->name(), idx);
        }

        QString key;
        if (!nameKey.isEmpty() && r.parameters.contains(nameKey)) {
            // 优先名称匹配；命中时先过类型校验，不通过就跳过（不再回退到 moduleId 兼容键）
            const QString wantId = r.parameters.value(nameKey + QStringLiteral("_typeid")).toString();
            const QString gotId = node->property("vfpNodeTypeId").toString();
            if (!wantId.isEmpty() && !gotId.isEmpty() && wantId != gotId) {
                ++skippedByType;
                handledKeys.insert(nameKey);
                problems << QStringLiteral("「%1」：算子类型与配方不一致").arg(nameKey);
                VFP_DEBUG << "配方跳过类型不匹配的算子:" << node->name()
                          << "配方类型:" << wantId << "当前类型:" << gotId;
                continue;
            }
            key = nameKey;
        }
        if (key.isEmpty()) {
            const QString legacy = QString::number(node->moduleId());
            if (r.parameters.contains(legacy)) {
                // 模块号跨工程会撞号：新版配方能查到这份参数原属于谁，只有"同类型且原名字
                // 已不在流程里"才认。这仍分不清"改过名"和"恰好撞号"，所以套用后要求人工核对。
                const QString owner = ownerOfLegacyKey(legacy);
                const QString wantId = r.parameters.value(owner + typeIdSuffix).toString();
                const QString gotId = node->property("vfpNodeTypeId").toString();
                if (owner.isEmpty() || (!sceneNameKeys.contains(owner) && wantId == gotId)) {
                    key = legacy;   // 旧配方（按 moduleId 存的）：名称没匹配上才退回这里
                    if (!owner.isEmpty()) {
                        handledKeys.insert(owner);
                        problems << QStringLiteral("「%1」：名称对不上，按模块号套用了配方里「%2」的参数")
                                        .arg(nameKey.isEmpty() ? node->fullName() : nameKey, owner);
                    }
                }
            }
        }
        if (key.isEmpty()) {
            problems << QStringLiteral("「%1」：配方里没有它的参数")
                            .arg(nameKey.isEmpty() ? node->fullName() : nameKey);
            continue;
        }

        const QByteArray jsonBytes = r.parameters[key].toString().toUtf8();
        QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
        handledKeys.insert(key);
        if (!doc.isObject()) {
            problems << QStringLiteral("「%1」：配方里的参数已损坏").arg(key);
            continue;
        }
        // P 复核：配方只应覆盖"配方参数"，不能把保存时那台算子的模块号/订阅写回目标节点。
        // 另三条复制路径（FlowScene/FlowSnippet/NodeTemplateStore）都显式剥掉这些身份键，
        // 否则目标节点号被改成源方案号，与 {模块号.参数名} 引用、结果表键全面错位。
        QJsonObject payload = doc.object();
        payload.remove(QStringLiteral("moduleId"));
        payload.remove(QStringLiteral("inputBindings"));
        payload.remove(QStringLiteral("id"));
        payload.remove(QStringLiteral("executionSuccess"));
        pending.append(qMakePair(node, payload));
    }
    // 反向核对：配方有、当前流程没有的算子。名称键必带 "_typeid" 伴随项，
    // 以此与 moduleId 兼容键区分（后者是同一算子的第二份索引，不能重复计）。
    for (auto it = r.parameters.constBegin(); it != r.parameters.constEnd(); ++it) {
        if (!it.key().endsWith(typeIdSuffix)) continue;
        const QString recipeKey = it.key().chopped(typeIdSuffix.size());
        if (r.parameters.contains(recipeKey) && !handledKeys.contains(recipeKey))
            problems << QStringLiteral("「%1」：当前流程里没有这个算子").arg(recipeKey);
    }
    // 旧版配方（只有 moduleId 键、没有名称键）里没被任何节点用上的条目也要报出来
    for (auto it = r.parameters.constBegin(); it != r.parameters.constEnd(); ++it) {
        const QString key = it.key();
        if (key.endsWith(typeIdSuffix) || key.endsWith(QStringLiteral("_type")))
            continue;
        bool numeric = false;
        key.toInt(&numeric);
        if (!numeric || handledKeys.contains(key) || !ownerOfLegacyKey(key).isEmpty())
            continue;
        problems << QStringLiteral("「模块 %1」：当前流程里没有这个算子（旧版配方按模块号）").arg(key);
    }
    if (mismatches)
        *mismatches = problems;
    if (mode == LoadMode::AllOrNothing && !problems.isEmpty()) {
        VFP_DEBUG << "Recipe" << name << "not applied (all-or-nothing):" << problems.size()
                  << "mismatches";
        return false;
    }
    int applied = 0;
    for (const auto &item : pending) {
        item.first->fromJson(item.second);
        ++applied;
    }
    VFP_DEBUG << "Applied recipe" << name << "to" << applied << "nodes (type mismatch skipped:"
              << skippedByType << ")";
    // 一个算子都没匹配上就是加载失败：以前这里无条件 return true，
    // 于是"提示加载成功"和"实际什么都没发生"可以同时出现。
    // 另外不再发 recipeListChanged——加载并不改动配方列表，发了只会误导监听者。
    return applied > 0;
}

bool RecipeManager::deleteRecipe(const QString &name)
{
    if (!recipeWriteAllowed()) return false;
    if (!m_recipes.contains(name)) return false;
    const Recipe removed = m_recipes.take(name);
    if (!saveToStorage()) {
        m_recipes[name] = removed;
        VFP_DEBUG << "删除配方落盘失败，已回滚内存变更:" << name;
        return false;
    }
    emit recipeListChanged();
    return true;
}

bool RecipeManager::renameRecipe(const QString &oldName, const QString &newName)
{
    // OP-083：改名会改写配方库并落盘；此前漏过写权限闸，可在只读/操作员态绕过。
    if (!recipeWriteAllowed()) return false;
    if (!m_recipes.contains(oldName) || newName.isEmpty()) return false;
    if (oldName == newName) return true;
    if (m_recipes.contains(newName)) return false;   // 不静默覆盖已有同名配方

    Recipe r = m_recipes.take(oldName);
    r.name = newName;
    m_recipes[newName] = r;
    if (!saveToStorage()) {
        m_recipes.remove(newName);
        r.name = oldName;
        m_recipes[oldName] = r;
        VFP_DEBUG << "改名配方落盘失败，已回滚内存变更:" << oldName << "->" << newName;
        return false;
    }
    emit recipeListChanged();
    return true;
}

bool RecipeManager::exportRecipe(const QString &name, const QString &filePath)
{
    // 导出会写外部文件（与方案导出同口径），写操作闸下必须拒绝。
    if (!recipeWriteAllowed()) return false;
    if (!m_recipes.contains(name)) return false;

    const Recipe &r = m_recipes[name];
    QJsonObject obj;
    obj[QStringLiteral("name")] = r.name;
    obj[QStringLiteral("description")] = r.description;
    obj[QStringLiteral("createdAt")] = r.createdAt.toString(Qt::ISODate);
    obj[QStringLiteral("modifiedAt")] = r.modifiedAt.toString(Qt::ISODate);

    QJsonObject params;
    for (auto it = r.parameters.constBegin(); it != r.parameters.constEnd(); ++it) {
        params[it.key()] = QJsonValue::fromVariant(it.value());
    }
    obj[QStringLiteral("parameters")] = params;

    QSaveFile file(filePath);   // 原子写：导出文件同样避免半份
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray payload = QJsonDocument(obj).toJson();
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

bool RecipeManager::importRecipe(const QString &filePath)
{
    if (!recipeWriteAllowed()) return false;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return false;

    QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();

    if (!doc.isObject()) return false;

    QJsonObject obj = doc.object();
    QString name = obj[QStringLiteral("name")].toString();
    if (name.isEmpty()) return false;

    Recipe r;
    r.name = name;
    r.description = obj[QStringLiteral("description")].toString();
    r.createdAt = QDateTime::fromString(obj[QStringLiteral("createdAt")].toString(), Qt::ISODate);
    r.modifiedAt = QDateTime::fromString(obj[QStringLiteral("modifiedAt")].toString(), Qt::ISODate);

    QJsonObject params = obj[QStringLiteral("parameters")].toObject();
    for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
        r.parameters[it.key()] = it.value().toVariant();
    }

    const bool hadOld = m_recipes.contains(name);
    const Recipe old = hadOld ? m_recipes.value(name) : Recipe();
    m_recipes[name] = r;
    if (!saveToStorage()) {
        if (hadOld) m_recipes[name] = old;
        else m_recipes.remove(name);
        VFP_DEBUG << "导入配方落盘失败，已回滚内存变更:" << name;
        return false;
    }
    emit recipeListChanged();
    return true;
}
