#include "DisplayImageConverter.h"

#include "OpencvUtil.h"

#include <QCoreApplication>
#include <QMetaObject>

DisplayImageConverter &DisplayImageConverter::instance()
{
    static DisplayImageConverter s_instance;
    static const bool s_affinityFixed = [] {
        if (QCoreApplication *app = QCoreApplication::instance()) {
            if (QThread::currentThread() != app->thread())
                s_instance.moveToThread(app->thread());
        }
        return true;
    }();
    Q_UNUSED(s_affinityFixed);
    return s_instance;
}

DisplayImageConverter::DisplayImageConverter(QObject *parent)
    : QObject(parent)
{
    m_thread = QThread::create([this]() { workerLoop(); });
    m_thread->setObjectName(QStringLiteral("DisplayImageConverter"));
    m_thread->start();
}

DisplayImageConverter::~DisplayImageConverter()
{
    {
        QMutexLocker locker(&m_mutex);
        m_stopping = true;
        m_cond.wakeAll();
    }
    if (m_thread) {
        m_thread->wait();
        delete m_thread;
        m_thread = nullptr;
    }
}

void DisplayImageConverter::requestPreview(QObject *receiver, quint64 generation,
                                           const ImageFrame &image, const QSize &targetSize,
                                           Callback callback)
{
    request(receiver, generation, image, targetSize, false, std::move(callback));
}

void DisplayImageConverter::requestFull(QObject *receiver, quint64 generation,
                                        const ImageFrame &image, Callback callback)
{
    request(receiver, generation, image, QSize(), true, std::move(callback));
}

void DisplayImageConverter::request(QObject *receiver, quint64 generation, const ImageFrame &image,
                                    const QSize &targetSize, bool full, Callback callback)
{
    if (!receiver || !image.isInitialized() || !callback)
        return;
    const quintptr key = reinterpret_cast<quintptr>(receiver);
    QMutexLocker locker(&m_mutex);
    if (m_stopping)
        return;
    auto it = m_slots.find(key);
    if (it == m_slots.end())
        it = m_slots.insert(key, Slot());
    Slot &slot = it.value();
    if (slot.hasPending)
        m_replaced.fetch_add(1, std::memory_order_relaxed);
    slot.receiver = receiver;
    slot.image = image;
    slot.targetSize = targetSize;
    slot.full = full;
    slot.generation = generation;
    slot.callback = std::move(callback);
    slot.hasPending = true;
    if (!slot.running) {
        slot.running = true;
        m_readyKeys.append(key);
        m_cond.wakeOne();
    }
}

void DisplayImageConverter::workerLoop()
{
    for (;;) {
        quintptr key = 0;
        {
            QMutexLocker locker(&m_mutex);
            while (!m_stopping && m_readyKeys.isEmpty())
                m_cond.wait(&m_mutex);
            if (m_stopping)
                return;
            key = m_readyKeys.takeFirst();
        }
        for (;;) {
            ImageFrame image;
            QSize targetSize;
            bool full = false;
            quint64 generation = 0;
            Callback callback;
            QPointer<QObject> receiver;
            {
                QMutexLocker locker(&m_mutex);
                auto it = m_slots.find(key);
                if (it == m_slots.end())
                    break;
                Slot &slot = it.value();
                if (!slot.hasPending) {
                    slot.running = false;
                    break;
                }
                image = slot.image;
                targetSize = slot.targetSize;
                full = slot.full;
                generation = slot.generation;
                callback = std::move(slot.callback);
                receiver = slot.receiver;
                slot.image = ImageFrame();
                slot.callback = nullptr;
                slot.hasPending = false;
            }
            if (receiver.isNull() || !callback)
                continue;
            const QImage result = full ? OpencvUtil::imageToQImage(image)
                                       : OpencvUtil::imageToDisplayQImage(image, targetSize);
            if (full)
                m_completedFulls.fetch_add(1, std::memory_order_relaxed);
            else
                m_completedPreviews.fetch_add(1, std::memory_order_relaxed);
            if (result.isNull())
                continue;
            QMetaObject::invokeMethod(this, [this, receiver, generation, result, callback]() {
                deliver(receiver, generation, result, callback);
            }, Qt::QueuedConnection);
        }
    }
}

void DisplayImageConverter::deliver(const QPointer<QObject> &receiver, quint64 generation,
                                    const QImage &image, const Callback &callback)
{
    if (receiver.isNull() || !callback)
        return;
    callback(generation, image);
}
