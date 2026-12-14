#include "winframeless.h"

#include <QWidget>

#ifdef Q_OS_WIN
#include <Windows.h>
#include <QtMath>
#endif

namespace winframeless {

#ifdef Q_OS_WIN
namespace {

typedef BOOL (WINAPI *AdjustWindowRectExForDpiFn)(LPRECT, DWORD, BOOL, DWORD, UINT);
typedef UINT (WINAPI *GetDpiForWindowFn)(HWND);

// 动态解析以兼容没有按窗口 DPI 计算边框的旧系统。
AdjustWindowRectExForDpiFn resolveAdjustWindowRectExForDpi()
{
    static AdjustWindowRectExForDpiFn fn = reinterpret_cast<AdjustWindowRectExForDpiFn>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi"));
    return fn;
}

// 无法查询窗口 DPI 时用系统默认边框。
UINT dpiOfWindow(HWND hwnd)
{
    if (!hwnd)
        return 0;

    static GetDpiForWindowFn fn = reinterpret_cast<GetDpiForWindowFn>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    return fn ? fn(hwnd) : 0;
}

// 只补偿被推出工作区的边框，不能计入系统标题栏高度。
bool maximizedFrameMargins(HWND hwnd, unsigned int dpi, qreal scale,
                           QMargins *frames)
{
    const UINT windowDpi = dpi > 0 ? dpi : dpiOfWindow(hwnd);

    RECT frame = {0, 0, 0, 0};
    const DWORD frameStyle = WS_OVERLAPPEDWINDOW & ~WS_CAPTION;
    AdjustWindowRectExForDpiFn adjustForDpi = resolveAdjustWindowRectExForDpi();
    const BOOL adjusted = (adjustForDpi && windowDpi > 0)
            ? adjustForDpi(&frame, frameStyle, FALSE, 0, windowDpi)
            : AdjustWindowRectEx(&frame, frameStyle, FALSE, 0);
    if (!adjusted)
        return false;

    // Qt 的应用缩放可能覆盖系统缩放，换算逻辑像素须用实际 DPR。
    *frames = QMargins(
        qRound(qAbs(static_cast<qreal>(frame.left)) / scale),
        qRound(qAbs(static_cast<qreal>(frame.top)) / scale),
        qRound(qAbs(static_cast<qreal>(frame.right)) / scale),
        qRound(qAbs(static_cast<qreal>(frame.bottom)) / scale));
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
void FramelessWindow::syncMargins(unsigned int dpi)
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
        if (!maximizedFrameMargins(hwnd, dpi, m_owner->devicePixelRatioF(),
                                   &frames)) {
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
#else
    Q_UNUSED(dpi)
#endif
}

} // namespace winframeless
