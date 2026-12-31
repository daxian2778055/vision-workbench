#pragma once

#include <QObject>
#include <QString>
#include <QMap>
#include <QJsonObject>
#include <QJsonArray>

class FlowScene;

/// Represents a single recipe (product configuration)
struct Recipe {
    QString name;
    QString description;
    QMap<QString, QVariant> parameters; // nodeId -> parameter values
    QDateTime createdAt;
    QDateTime modifiedAt;
};

/// Manages recipes (product configurations) for the vision platform
class RecipeManager : public QObject
{
    Q_OBJECT

public:
    static RecipeManager *instance();

    /// 配方写入/删除/加载/导入导出的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString configWriteRefusalReason();

    /// Save the current flow scene as a recipe
    bool saveRecipe(const QString &name, const QString &description, FlowScene *scene);
    
    /// 配方套用方式（WS-02b）
    enum class LoadMode {
        Partial,       ///< 能套多少套多少，差异写进 mismatches（WS-02a）
        AllOrNothing,  ///< 先校验全部算子，任一差异都不写回任何节点并返回 false
    };

    /// Load a recipe into the given flow scene
    /// 至少套用一个算子即返回 true；mismatches 逐条列出需要核对的部分（配方有而流程没有、
    /// 类型不符、流程有而配方没有、名称不同只按模块号对应）。非空时调用方不得报"成功"。
    /// AllOrNothing：任一算子校验不通过时全部放弃，所有参数保持套用前状态。
    bool loadRecipe(const QString &name, FlowScene *scene, QStringList *mismatches = nullptr,
                    LoadMode mode = LoadMode::Partial);
    
    /// Delete a recipe
    bool deleteRecipe(const QString &name);
    
    /// Rename a recipe
    bool renameRecipe(const QString &oldName, const QString &newName);
    
    /// Get all recipe names
    QStringList recipeNames() const;
    
    /// Get a recipe by name
    Recipe recipe(const QString &name) const;
    
    /// Export recipe to JSON file
    bool exportRecipe(const QString &name, const QString &filePath);
    
    /// Import recipe from JSON file
    bool importRecipe(const QString &filePath);

    /// 仅测试用：把存储文件重定向到指定路径。storagePath() 是每次读写时现算的，
    /// 因此在写之前设置即可生效（否则测试会写进真实用户 AppData 的 recipes.json）。
    static void setStoragePathOverride(const QString &path);

signals:
    void recipeListChanged();

private:
    RecipeManager(QObject *parent = nullptr);
    ~RecipeManager();
    RecipeManager(const RecipeManager &) = delete;
    RecipeManager &operator=(const RecipeManager &) = delete;

    void loadFromStorage();
    bool saveToStorage();
    QString storagePath() const;

    QMap<QString, Recipe> m_recipes;
};
