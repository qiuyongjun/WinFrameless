#include "winframeless.h"

#include <QWidget>

#ifdef Q_OS_WIN
#include <Windows.h>
#include <QtMath>
#endif

namespace winframeless {

#ifdef Q_OS_WIN
namespace {

// WM_NCCALCSIZE 让客户区铺满窗口。按实际越界量补偿，样式估算可能少算一像素。
bool maximizedFrameMargins(HWND hwnd, qreal scale, QMargins *frames)
{
    RECT window = {};
    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!GetWindowRect(hwnd, &window) || !GetMonitorInfoW(monitor, &info))
        return false;

    // 两个矩形都用屏幕坐标，先相减再按窗口 DPR 换算，兼容负坐标副屏。
    const RECT &work = info.rcWork;
    *frames = QMargins(qRound(qMax(0L, work.left - window.left) / scale),
                       qRound(qMax(0L, work.top - window.top) / scale),
                       qRound(qMax(0L, window.right - work.right) / scale),
                       qRound(qMax(0L, window.bottom - work.bottom) / scale));
    return true;
}

} // namespace
#endif

// 手动设置的基线不包含最大化补偿。
void FramelessWindow::setContentsMargins(const QMargins &margins)
{
    m_margins = margins;
    m_marginsCaptured = true;
    if (m_owner)
        m_owner->setContentsMargins(m_margins + m_frames);
}

void FramelessWindow::setContentsMargins(int left, int top, int right, int bottom)
{
    setContentsMargins(QMargins(left, top, right, bottom));
}

// 对调用方隐藏原生边框补偿。
QMargins FramelessWindow::contentsMargins() const
{
    if (!m_owner)
        return m_margins;
    return m_owner->contentsMargins() - m_frames;
}

// 保持内容矩形与对外报告的边距一致。
QRect FramelessWindow::contentsRect() const
{
    if (!m_owner)
        return QRect();

    QRect rect = m_owner->contentsRect();
    rect.adjust(-m_frames.left(), -m_frames.top(),
                m_frames.right(), m_frames.bottom());
    return rect;
}

void FramelessWindow::getContentsMargins(int *left, int *top, int *right, int *bottom) const
{
    const QMargins margins = contentsMargins();
    if (left)
        *left = margins.left();
    if (top)
        *top = margins.top();
    if (right)
        *right = margins.right();
    if (bottom)
        *bottom = margins.bottom();
}

// 构造时 setupUi 可能还未设置最终边距。
void FramelessWindow::ensureBaseMargins()
{
    if (m_marginsCaptured || !m_owner)
        return;

    m_margins = m_owner->contentsMargins();
    m_marginsCaptured = true;
}

// 原生还原早于 Qt 状态通知，用 IsZoomed 避免补偿滞后一拍。
void FramelessWindow::syncMargins()
{
#ifdef Q_OS_WIN
    if (!m_owner)
        return;

    ensureBaseMargins();

    // 宿主直接改过边距时，保留新的基线并剔除当前补偿。
    {
        const QMargins current = m_owner->contentsMargins();
        if (current != m_margins + m_frames) {
            const QMargins adopted = current - m_frames;
            m_margins = QMargins(qMax(0, adopted.left()), qMax(0, adopted.top()),
                                 qMax(0, adopted.right()), qMax(0, adopted.bottom()));
        }
    }

    HWND hwnd = reinterpret_cast<HWND>(m_owner->internalWinId());
    if (hwnd && IsZoomed(hwnd) && !m_owner->isFullScreen()) {
        QMargins frames;
        if (!maximizedFrameMargins(hwnd, m_owner->devicePixelRatioF(), &frames)) {
            return;
        }

        if (!m_maximizedMarginsApplied || m_frames != frames) {
            m_frames = frames;
            m_maximizedMarginsApplied = true;
            m_owner->setContentsMargins(m_margins + m_frames);
        }
    } else {
        if (m_maximizedMarginsApplied || m_frames != QMargins()) {
            m_frames = QMargins();
            m_maximizedMarginsApplied = false;
            m_owner->setContentsMargins(m_margins);
        }
    }
#endif
}

} // namespace winframeless
