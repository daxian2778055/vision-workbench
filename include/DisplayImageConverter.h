#pragma once

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QThread>
#include <QVector>
#include <QWaitCondition>
#include <atomic>
#include <functional>

#include "ImageFrame.h"

/// WS-22：显示图像后台转换器。
///
/// 界面线程只投递 ImageFrame（引用计数浅拷贝）与目标显示尺寸；缩放、颜色转换与
/// ImageFrame→QImage 拷贝都在本类的工作线程完成，结果排队回目标对象所在线程。
/// 同一目标同一类别（预览/全分辨率）只保留最新一次请求：界面卡住或高频出图时旧请求被
/// 覆盖丢弃，不会按轮数堆积大图。放大查看/存图/取像素需要原始像素时走 requestFull。
class DisplayImageConverter : public QObject
{
    Q_OBJECT
public:
    using Callback = std::function<void(quint64 generation, const QImage &image)>;

    /// 首次调用应在 GUI 线程（HalconWindow::setImage）；若从其它线程首次调用会挂到应用主线程。
    static DisplayImageConverter &instance();

    /// 任意线程：请求显示尺寸预览（保持宽高比、不放大；targetSize 为设备像素）。
    void requestPreview(QObject *receiver, quint64 generation, const ImageFrame &image,
                        const QSize &targetSize, Callback callback);
    /// 任意线程：请求全分辨率 QImage（放大查看/取像素/存图用）。
    void requestFull(QObject *receiver, quint64 generation, const ImageFrame &image,
                     Callback callback);

    /// 诊断/测试：已完成转换数、被新请求覆盖的请求数。
    quint64 completedPreviews() const { return m_completedPreviews.load(std::memory_order_relaxed); }
    quint64 completedFulls() const { return m_completedFulls.load(std::memory_order_relaxed); }
    quint64 replacedRequests() const { return m_replaced.load(std::memory_order_relaxed); }

private:
    explicit DisplayImageConverter(QObject *parent = nullptr);
    ~DisplayImageConverter() override;

    struct Slot {
        QPointer<QObject> receiver;
        ImageFrame image;
        QSize targetSize;
        bool full = false;
        quint64 generation = 0;
        Callback callback;
        bool hasPending = false;
        bool running = false;
    };

    void request(QObject *receiver, quint64 generation, const ImageFrame &image,
                 const QSize &targetSize, bool full, Callback callback);
    void workerLoop();
    void deliver(const QPointer<QObject> &receiver, quint64 generation, const QImage &image,
                 const Callback &callback);

    QThread *m_thread = nullptr;
    QMutex m_mutex;
    QWaitCondition m_cond;
    bool m_stopping = false;
    QHash<quintptr, Slot> m_slots;
    QVector<quintptr> m_readyKeys;
    std::atomic<quint64> m_completedPreviews{0};
    std::atomic<quint64> m_completedFulls{0};
    std::atomic<quint64> m_replaced{0};
};
