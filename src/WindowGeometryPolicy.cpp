#include "WindowGeometryPolicy.h"
#include <QtGlobal>

WindowClampResult clampWindowToAvailable(const QRect &available, const QRect &frame,
                                         const QSize &contentSize)
{
    WindowClampResult result;
    result.size = contentSize;
    result.position = frame.topLeft();
    if (available.isEmpty() || contentSize.isEmpty())
        return result;
    const int frameW = qMax(0, frame.width() - contentSize.width());
    const int frameH = qMax(0, frame.height() - contentSize.height());
    const int maxW = qMax(640, available.width() - frameW);
    const int maxH = qMax(480, available.height() - frameH);
    const int newW = qMin(contentSize.width(), maxW);
    const int newH = qMin(contentSize.height(), maxH);
    const int newFrameW = newW + frameW;
    const int newFrameH = newH + frameH;
    int x = frame.x();
    int y = frame.y();
    if (x + newFrameW - 1 > available.right())
        x = available.right() - newFrameW + 1;
    if (y + newFrameH - 1 > available.bottom())
        y = available.bottom() - newFrameH + 1;
    if (x < available.left())
        x = available.left();
    if (y < available.top())
        y = available.top();
    result.size = QSize(newW, newH);
    result.position = QPoint(x, y);
    result.sizeChanged = (result.size != contentSize);
    result.positionChanged = (result.position != frame.topLeft());
    return result;
}
