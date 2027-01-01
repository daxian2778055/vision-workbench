#include "WindowGeometryPolicy.h"
#include <QtGlobal>
#include <QDialog>
#include <QGuiApplication>
#include <QScreen>

QSize windowMaxContentSize(const QRect &available, const QRect &frame, const QSize &contentSize)
{
    const int frameW = qMax(0, frame.width() - contentSize.width());
    const int frameH = qMax(0, frame.height() - contentSize.height());
    return QSize(qMax(640, available.width() - frameW), qMax(480, available.height() - frameH));
}

QRect hostCappedAvailableRect(const QRect &screenAvail, const QRect &hostFrame)
{
    if (!hostFrame.isValid() || hostFrame.width() < 640 || hostFrame.height() < 480)
        return screenAvail;
    const QRect capped = screenAvail.intersected(hostFrame);
    if (capped.width() >= 640 && capped.height() >= 480)
        return capped;
    return screenAvail;
}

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
    const QSize maxSize = windowMaxContentSize(available, frame, contentSize);
    const int newW = qMin(contentSize.width(), maxSize.width());
    const int newH = qMin(contentSize.height(), maxSize.height());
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

void clampDialogToAvailableScreen(QDialog *dialog)
{
    if (!dialog || dialog->isFullScreen() || dialog->isMaximized())
        return;
    QScreen *scr = dialog->screen();
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    if (!scr)
        return;
    const WindowClampResult clamp = clampWindowToAvailable(
        scr->availableGeometry(), dialog->frameGeometry(), dialog->size());
    if (clamp.sizeChanged)
        dialog->resize(clamp.size);
    if (clamp.positionChanged)
        dialog->move(clamp.position);
}
