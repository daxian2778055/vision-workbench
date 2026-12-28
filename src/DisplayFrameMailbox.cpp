#include "DisplayFrameMailbox.h"

#include "FlowExecutor.h"

DisplayFrameMailbox::DisplayFrameMailbox(QObject *parent)
    : QObject(parent)
{
}

void DisplayFrameMailbox::post(const QPointer<FlowExecutor> &executor,
                               const QPointer<NodeBase> &node, const ImageFrame &image,
                               quint64 generation, bool ready)
{
    if (!image.IsInitialized())
        return;
    bool wake = false;
    {
        QMutexLocker locker(&m_mutex);
        QHash<quintptr, Frame> &map = ready ? m_ready : m_available;
        const quintptr key = reinterpret_cast<quintptr>(node.data());
        if (map.contains(key))
            ++m_replaced;
        Frame frame;
        frame.executor = executor;
        frame.node = node;
        frame.image = image;
        frame.generation = generation;
        frame.ready = ready;
        map.insert(key, frame);
        if (!m_wakeScheduled) {
            m_wakeScheduled = true;
            wake = true;
        }
    }
    if (wake)
        emit framesPending();
}

QVector<DisplayFrameMailbox::Frame> DisplayFrameMailbox::takeAll()
{
    QMutexLocker locker(&m_mutex);
    m_wakeScheduled = false;
    QVector<Frame> out;
    out.reserve(m_ready.size() + m_available.size());
    for (auto it = m_ready.cbegin(); it != m_ready.cend(); ++it)
        out.append(it.value());
    for (auto it = m_available.cbegin(); it != m_available.cend(); ++it)
        out.append(it.value());
    m_ready.clear();
    m_available.clear();
    return out;
}

int DisplayFrameMailbox::pendingCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_ready.size() + m_available.size();
}

quint64 DisplayFrameMailbox::replacedCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_replaced;
}
