#include "OpenCvThreadPolicy.h"

#include <opencv2/core/utility.hpp>

#include <QMutex>
#include <QMutexLocker>

#include <algorithm>

namespace {

QMutex &policyMutex()
{
    static QMutex mutex;
    return mutex;
}

int &activeCount()
{
    static int count = 0;
    return count;
}

int idealCount()
{
    // 首次调用发生在任何 setNumThreads 之前：取 OpenCV 启动默认线程数（逻辑核数）。
    static const int ideal = std::max(1, cv::getNumThreads());
    return ideal;
}

void applyLocked()
{
    cv::setNumThreads(OpenCvThreadPolicy::poolThreadsFor(activeCount()));
}

} // namespace

namespace OpenCvThreadPolicy {

int idealThreads()
{
    return idealCount();
}

int poolThreadsFor(int activeFlows)
{
    const int ideal = idealCount();
    if (activeFlows <= 1)
        return ideal;
    return std::max(1, ideal - (activeFlows - 1));
}

int activeFlows()
{
    QMutexLocker locker(&policyMutex());
    return activeCount();
}

int appliedThreads()
{
    return cv::getNumThreads();
}

int acquire()
{
    QMutexLocker locker(&policyMutex());
    ++activeCount();
    applyLocked();
    return activeCount();
}

int release()
{
    QMutexLocker locker(&policyMutex());
    if (activeCount() > 0)
        --activeCount();
    applyLocked();
    return activeCount();
}

} // namespace OpenCvThreadPolicy
