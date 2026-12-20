#pragma once

#include <QHash>
#include <QMap>
#include <QReadWriteLock>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <algorithm>
#include <iterator>
#include <memory>
#include <utility>

/// 线程安全参数表：接口兼容 QMap<QString, QVariant> 的常用子集。
///
/// 背景：参数表同时被界面线程（参数面板/配置对话框/看板）与执行线程（节点 run/process）
/// 访问；QMap 并发读写会破坏内部结构（随机崩溃、或把旧值喂进算子——工业平台最坏故障）。
/// 本类型把所有读写统一到 QReadWriteLock 下：
///   - `params[key] = value`          → 加锁写入（WriteProxy 代理赋值）
///   - `params.value/contains/keys/...` → 加锁读取；当前线程有轮次视图时优先读该视图
///   - `params.insert/remove/clear`   → 加锁写入正式表
///   - `params.snapshot()`            → 当前线程可见快照（遍历期间不持锁）
///   - `snapshotFormal(core)`         → 只取正式表，供保存/工程序列化
///
/// OP-033：轮次配置在轮首复制为执行视图。表达式解析和参数订阅只修改当前线程的视图，
/// 不再把解析值写回正式表；因此保存、参数面板和“取消编辑”始终面对用户输入的原文。
/// 视图是线程局部的，GUI 线程不会读到 worker 的临时解析值。
///
/// 共享化（切片 C 立项书 P2 期段一）：参数本体（映射＋读写锁）收进内核 Core（纯数据、
/// 非 QObject），节点壳持 shared_ptr，快照捕获时再入快照列一份——壳先亡（场景销毁）
/// 时参数表仍活着，执行线程经快照列可读（立项书 §13.1 净收益）。拷贝与赋值仍禁用，
/// 因此不存在内核被意外共享成两份口径的风险。
class ThreadSafeParams
{
public:
    /// 参数内核（映射＋读写锁）。公开仅为让快照列持完整类型；内核指针只该被持有，
    /// 读写一律走下方加锁方法，绕锁直摸映射不在契约之内。
    struct Core
    {
        mutable QReadWriteLock lock;
        QMap<QString, QVariant> map;
        /// 声明配置的单调修订号。只有显式配置写入且值确实变化时递增；
        /// 算子运行期结果/状态写回不递增，避免“配置版本”每轮都变化。
        quint64 configurationRevision = 0;
    };

    using CorePtr = std::shared_ptr<Core>;
    using ParamMap = QMap<QString, QVariant>;
    using ViewMap = QHash<const Core *, ParamMap>;

    ThreadSafeParams() : m_core(std::make_shared<Core>()) {}
    ThreadSafeParams(const ThreadSafeParams &) = delete;
    ThreadSafeParams &operator=(const ThreadSafeParams &) = delete;

    /// 参数内核共享句柄（立项书 §13.2 补充行：增（拷贝）可在图锁内＝纯原子加；
    /// 减（可能真析构内核）不得在任何其他锁的临界区内）。仅供快照列持有。
    const CorePtr &core() const { return m_core; }

    // ---- 轮次执行视图（仅执行线程使用）----
    static void beginExecutionView(const CorePtr &core, const ParamMap &frozen)
    {
        if (!core)
            return;
        executionViews().insert(core.get(), frozen);
    }

    /// 只修改当前线程的执行视图，不碰正式表（表达式解析/订阅覆盖使用）。
    static void setExecutionValue(const CorePtr &core, const QString &key, const QVariant &value)
    {
        if (!core)
            return;
        auto it = executionViews().find(core.get());
        if (it != executionViews().end())
            it->insert(key, value);
    }

    static void restoreExecutionValue(const CorePtr &core, const QString &key, const QVariant &value)
    {
        setExecutionValue(core, key, value);
    }

    /// 局部执行/内联子流程可嵌套：保存旧视图并在结束后恢复。
    class ExecutionViewScope
    {
    public:
        ExecutionViewScope(const CorePtr &core, const ParamMap &frozen)
            : m_core(core)
        {
            if (!m_core)
                return;
            const auto previous = executionViews().constFind(m_core.get());
            if (previous != executionViews().cend()) {
                m_hadPrevious = true;
                m_previousValue = previous.value();
            }
            beginExecutionView(m_core, frozen);
        }

        ~ExecutionViewScope()
        {
            if (!m_core)
                return;
            if (m_hadPrevious)
                executionViews().insert(m_core.get(), m_previousValue);
            else
                executionViews().remove(m_core.get());
        }

    private:
        CorePtr m_core;
        ParamMap m_previousValue;
        bool m_hadPrevious = false;
    };

    static bool hasExecutionView(const CorePtr &core)
    {
        return core && executionViews().contains(core.get());
    }

    static quint64 configurationRevision(const CorePtr &core)
    {
        if (!core)
            return 0;
        QReadLocker locker(&core->lock);
        return core->configurationRevision;
    }

    /// 保存/序列化专用：永远不包含当前线程的表达式解析值。
    static ParamMap snapshotFormal(const CorePtr &core)
    {
        if (!core)
            return {};
        QReadLocker locker(&core->lock);
        return core->map;
    }

    /// `params[key] = value` 的写入代理（不能安全返回内部引用，故用代理对象）
    class WriteProxy
    {
    public:
        WriteProxy(ThreadSafeParams *owner, QString key)
            : m_owner(owner), m_key(std::move(key)) {}

        WriteProxy &operator=(const QVariant &value)
        {
            m_owner->insert(m_key, value);
            return *this;
        }
        /// 代理到代理赋值：把右侧键的当前值写入左侧键。
        /// 不显式定义时编译器生成隐式拷贝赋值，`params[a] = params[b]` 会静默变成 no-op
        /// （两个下标表达式都是 WriteProxy，重载决议选拷贝赋值而不是 operator=(const QVariant&)；
        /// EXEC-57/58 实测两处原因键因此从未写入）。
        WriteProxy &operator=(const WriteProxy &other)
        {
            m_owner->insert(m_key, other.toVariant());
            return *this;
        }
        /// 当前键的值（加锁拷贝；代理到代理赋值与显式读取共用）。
        QVariant toVariant() const { return m_owner->value(m_key); }
        /// 读取路径：`params[key].toInt()` 之类（返回加锁拷贝，不插入缺失键）
        operator QVariant() const { return m_owner->value(m_key); }
        // QVariant 常用方法的直通（C++ 不会对成员访问做用户定义转换，
        // 所以 `params[k].toString()` 必须显式转发）
        QString toString() const { return m_owner->value(m_key).toString(); }
        int toInt() const { return m_owner->value(m_key).toInt(); }
        double toDouble() const { return m_owner->value(m_key).toDouble(); }
        bool toBool() const { return m_owner->value(m_key).toBool(); }
        QByteArray toByteArray() const { return m_owner->value(m_key).toByteArray(); }
        bool isValid() const { return m_owner->value(m_key).isValid(); }
        bool isNull() const { return m_owner->value(m_key).isNull(); }

    private:
        ThreadSafeParams *m_owner;
        QString m_key;
    };

    // ---- 读取（读锁；执行视图优先）----
    QVariant value(const QString &key) const
    {
        const auto view = findView();
        if (view != executionViews().cend() && view->contains(key))
            return view->value(key);
        QReadLocker locker(&m_core->lock);
        return m_core->map.value(key);
    }
    QVariant value(const QString &key, const QVariant &def) const
    {
        const auto view = findView();
        if (view != executionViews().cend() && view->contains(key))
            return view->value(key);
        QReadLocker locker(&m_core->lock);
        return m_core->map.value(key, def);
    }
    bool contains(const QString &key) const
    {
        const auto view = findView();
        if (view != executionViews().cend() && view->contains(key))
            return true;
        QReadLocker locker(&m_core->lock);
        return m_core->map.contains(key);
    }
    bool isEmpty() const
    {
        return size() == 0;
    }
    int size() const
    {
        QReadLocker locker(&m_core->lock);
        const int formalSize = m_core->map.size();
        locker.unlock();
        const auto view = findView();
        if (view == executionViews().cend())
            return formalSize;
        QSet<QString> keys;
        for (auto it = view->cbegin(); it != view->cend(); ++it)
            keys.insert(it.key());
        QReadLocker relocked(&m_core->lock);
        for (auto it = m_core->map.cbegin(); it != m_core->map.cend(); ++it)
            keys.insert(it.key());
        return keys.size();
    }
    int count() const { return size(); }
    QStringList keys() const
    {
        const auto view = findView();
        if (view == executionViews().cend()) {
            // 无执行视图是节点执行/序列化的常见路径。QMap::keys() 已按键排序，
            // 不要再经 QSet 去重后重新排序；每轮多次枚举参数名时这是纯额外分配。
            QReadLocker locker(&m_core->lock);
            return m_core->map.keys();
        }

        QReadLocker locker(&m_core->lock);
        const QStringList formalKeys = m_core->map.keys();
        locker.unlock();

        // 视图通常包含正式表的全部键（轮首快照）。只收集视图新增键，避免把
        // 每个正式键再插入 QSet；有新增键时与已有序的正式键做一次线性归并。
        QStringList extraKeys;
        for (auto it = view->cbegin(); it != view->cend(); ++it) {
            if (!std::binary_search(formalKeys.cbegin(), formalKeys.cend(), it.key()))
                extraKeys.append(it.key());
        }
        if (extraKeys.isEmpty())
            return formalKeys;
        extraKeys.sort();

        QStringList result;
        result.reserve(formalKeys.size() + extraKeys.size());
        std::merge(formalKeys.cbegin(), formalKeys.cend(),
                   extraKeys.cbegin(), extraKeys.cend(),
                   std::back_inserter(result));
        return result;
    }
    QList<QVariant> values() const
    {
        const QStringList allKeys = keys();
        QList<QVariant> result;
        result.reserve(allKeys.size());
        for (const QString &key : allKeys)
            result.append(value(key));
        return result;
    }
    /// 当前线程可见快照。序列化必须显式调用 snapshotFormal(core)。
    ParamMap snapshot() const
    {
        ParamMap result = snapshotFormal(m_core);
        const auto view = findView();
        if (view != executionViews().cend()) {
            for (auto it = view->cbegin(); it != view->cend(); ++it)
                result.insert(it.key(), it.value());
        }
        return result;
    }

    // ---- 写入（写锁）----
    void insert(const QString &key, const QVariant &value)
    {
        {
            QWriteLocker locker(&m_core->lock);
            m_core->map.insert(key, value);
        }
        // 算子运行期写结果后，同一线程的后续读取必须看到新结果；其他线程的
        // 配置写入不会进入本线程的冻结视图，因此仍在下一轮生效。
        auto view = executionViews().find(m_core.get());
        if (view != executionViews().end())
            view->insert(key, value);
    }

    /// 显式用户配置写入：只改正式表并在值变化时推进修订号。
    /// 即使当前线程正在执行，也不修改本轮冻结视图；新值严格从下一轮生效。
    /// 算子运行期状态/结果请继续走 insert。
    void insertConfiguration(const QString &key, const QVariant &value)
    {
        QWriteLocker locker(&m_core->lock);
        const auto it = m_core->map.constFind(key);
        if (it == m_core->map.cend() || it.value() != value)
            ++m_core->configurationRevision;
        m_core->map.insert(key, value);
    }

    void remove(const QString &key)
    {
        {
            QWriteLocker locker(&m_core->lock);
            m_core->map.remove(key);
        }
        auto view = executionViews().find(m_core.get());
        if (view != executionViews().end())
            view->remove(key);
    }
    void clear()
    {
        {
            QWriteLocker locker(&m_core->lock);
            m_core->map.clear();
        }
        auto view = executionViews().find(m_core.get());
        if (view != executionViews().end())
            view->clear();
    }

    // ---- 下标：写用代理，读返回加锁拷贝 ----
    WriteProxy operator[](const QString &key) { return WriteProxy(this, key); }
    QVariant operator[](const QString &key) const { return value(key); }

private:
    static ViewMap &executionViews()
    {
        // 每个执行线程独立：worker、同步 GUI 调试执行、子流程内联执行互不串值。
        thread_local ViewMap views;
        return views;
    }

    ViewMap::const_iterator findView() const
    {
        return executionViews().constFind(m_core.get());
    }

    CorePtr m_core;
};
