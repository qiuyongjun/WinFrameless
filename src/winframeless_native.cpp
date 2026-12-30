#include "winframeless.h"

#include <QDebug>
#include <QTimer>
#include <QWidget>
#include <QtMath>

#ifdef Q_OS_WIN
#include <Windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#endif

namespace winframeless {

#ifdef Q_OS_WIN
namespace {

// SetWindowSubclass 的登记 ID：同一窗口由本库只登记一次，值仅在本库内区分用。
const UINT_PTR kWinFramelessSubclassId = 0x5746; // 'WF'

// Qt 5.11.1 的 nativeEvent 参数是 MSG* 的指针，其余版本直接是 MSG*。
MSG *windowsMessage(void *message)
{
#if (QT_VERSION == QT_VERSION_CHECK(5, 11, 1))
    return *reinterpret_cast<MSG **>(message);
#else
    return reinterpret_cast<MSG *>(message);
#endif
}

// 客户区铺满窗口，Win11 圆角会裁掉四角的内容。
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#  define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
static const DWORD kDwmcpDoNotRound = 1; // DWM_WINDOW_CORNER_PREFERENCE::DWMWCP_DONOTROUND

// 兼容尚未提供此消息定义的旧 SDK。
#ifndef WM_DPICHANGED
#  define WM_DPICHANGED 0x02E0
#endif

// 高倍缩放时四舍五入会把最外侧物理像素映射到窗口之外。
QPoint qtLocalPosFromPhysical(QWidget *owner, int x, int y)
{
    const qreal dpr = owner->devicePixelRatioF();
    return QPoint(qFloor(x / dpr), qFloor(y / dpr));
}

// 先转客户区再换算 DPR，避免混合缩放下副屏原点偏移。
QPoint qtLocalPos(HWND hwnd, QWidget *owner, LPARAM lParam)
{
    POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    if (!hwnd || !ScreenToClient(hwnd, &pt))
        return QPoint();

    return qtLocalPosFromPhysical(owner, pt.x, pt.y);
}

// 窗口持有捕获时鼠标消息按客户区投递，lParam 已是客户区物理像素。
QPoint qtLocalPosFromClient(QWidget *owner, LPARAM lParam)
{
    return qtLocalPosFromPhysical(owner, GET_X_LPARAM(lParam),
                                  GET_Y_LPARAM(lParam));
}

} // namespace
#endif

// 关闭 DWM 合成时无法提供完整的窗口增强。
bool FramelessWindow::isSupported()
{
#ifdef Q_OS_WIN
    BOOL composition = FALSE;
    return SUCCEEDED(DwmIsCompositionEnabled(&composition)) && composition;
#else
    return false;
#endif
}

// 禁用最大化前先还原，避免窗口停在无法通过按钮退出的状态。
// 最小化时系统会清掉 WS_MAXIMIZE，"还原成最大化"的记忆改存在窗口放置信息里，
// 这里不动最小化窗口（不把它从任务栏弹出）；用户还原时的纠正见 WM_SIZE 分支。
void FramelessWindow::restoreIfCannotMaximize()
{
    if (!m_owner || m_owner->isFullScreen())
        return;

#ifdef Q_OS_WIN
    if (HWND hwnd = reinterpret_cast<HWND>(m_owner->internalWinId())) {
        if (IsZoomed(hwnd))
            SendMessageW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
        return;
    }
#endif

    if (m_owner->isMaximized())
        m_owner->showNormal();
}

// 原生窗口建立后再改样式，提前调用 winId() 会连带创建兄弟控件的原生句柄。
void FramelessWindow::applyNativeStyle()
{
#ifdef Q_OS_WIN
    if (!m_owner || !m_owner->internalWinId())
        return;

    // Qt 全屏期间会临时接管样式，退出后再补应用。
    if (m_owner->isFullScreen()) {
        m_fullscreenStyleSkipped = true;
        return;
    }
    m_fullscreenStyleSkipped = false;

    HWND hwnd = reinterpret_cast<HWND>(m_owner->internalWinId());

    // 须先接管 WM_NCCALCSIZE，再触发 SWP_FRAMECHANGED。
    installNativeHook();

    const LONG_PTR oldStyle = GetWindowLongPtr(hwnd, GWL_STYLE);
    LONG_PTR newStyle = oldStyle;

    if (m_resizable)
        newStyle |= WS_THICKFRAME;
    else
        newStyle &= ~static_cast<LONG_PTR>(WS_THICKFRAME);

    if (m_resizable && m_aeroEnabled)
        newStyle |= WS_MAXIMIZEBOX;
    else
        newStyle &= ~static_cast<LONG_PTR>(WS_MAXIMIZEBOX);

    if (m_aeroEnabled)
        newStyle |= WS_CAPTION;
    else
        newStyle &= ~static_cast<LONG_PTR>(WS_CAPTION);

    QPointer<FramelessWindow> guard(this);
    if (newStyle != oldStyle) {
        SetWindowLongPtr(hwnd, GWL_STYLE, newStyle);
        SetWindowPos(hwnd, 0, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    // SWP_FRAMECHANGED 同步经子类链与 Qt 窗口过程派发消息，宿主 nativeEvent 可在
    // 此时销毁本对象；返回后未确认存活就访问 m_aeroEnabled 等成员会读写已释放内存。
    if (!guard || !m_owner)
        return;

    const MARGINS shadow = m_aeroEnabled ? MARGINS{1, 1, 1, 1}
                                         : MARGINS{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd, &shadow);

    // 旧系统忽略不支持的圆角属性。
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE,
                          &kDwmcpDoNotRound,
                          static_cast<DWORD>(sizeof(kDwmcpDoNotRound)));

    // 样式变化后边框厚度可能改变。
    m_maximizedMarginsApplied = false;
    syncMargins();
#else
    Q_UNUSED(m_owner)
#endif
}

// 只释放当前窗口持有的捕获，不影响其他窗口的鼠标操作。
void FramelessWindow::releaseMouseCapture()
{
#ifdef Q_OS_WIN
    if (m_owner) {
        HWND hwnd = reinterpret_cast<HWND>(m_owner->internalWinId());
        if (hwnd && GetCapture() == hwnd)
            ReleaseCapture();
    }
#endif
}

// 走系统命令以同步原生最大化标志、Qt 窗口状态和贴靠行为。
void FramelessWindow::toggleMaximized()
{
    if (!m_owner || !canMaximize())
        return;

#ifdef Q_OS_WIN
    HWND hwnd = reinterpret_cast<HWND>(m_owner->internalWinId());
    if (hwnd) {
        const bool zoomed = IsZoomed(hwnd) != FALSE;
        SendMessageW(hwnd, WM_SYSCOMMAND, zoomed ? SC_RESTORE : SC_MAXIMIZE, 0);
        return;
    }
#endif

    if (m_owner->isMaximized())
        m_owner->showNormal();
    else
        m_owner->showMaximized();
}

// 兼容仍由 QWidget 手动转发原生消息的接入方。
bool FramelessWindow::nativeEvent(const QByteArray &eventType, void *message,
                                  NativeEventResult *result)
{
#ifdef Q_OS_WIN
    if (eventType != QByteArrayLiteral("windows_generic_MSG") &&
            eventType != QByteArrayLiteral("windows_dispatcher_MSG"))
        return false;
    if (!message || !result)
        return false;

    MSG *msg = windowsMessage(message);
    if (!msg)
        return false;

    return handleWindowsMessage(msg, result);
#else
    Q_UNUSED(eventType)
    Q_UNUSED(message)
    Q_UNUSED(result)
    return false;
#endif
}

#ifdef Q_OS_WIN
// 仅拦截需要由库接管的消息，其他消息继续传给 Qt。
// 约定：任何可能发出 maximizeButtonHoverChanged 的调用之后必须立即 return，
// 不能再读写成员——槽函数允许同步销毁本对象（见 tests 的遮罩场景）。
bool FramelessWindow::handleWindowsMessage(void *message, NativeEventResult *result)
{
    if (!m_owner)
        return false;

    MSG *msg = reinterpret_cast<MSG *>(message);

    switch (msg->message) {
    case WM_NCCALCSIZE:
        // 两种参数格式都保留系统给出的窗口矩形，让客户区铺满窗口。
        *result = 0;
        return true;

    case WM_WINDOWPOSCHANGING: {
        // 分数缩放可能造成一像素偏差，Qt 5 会因此意外退出全屏。
        if (!m_owner->isFullScreen())
            return false;

        WINDOWPOS *pos = reinterpret_cast<WINDOWPOS *>(msg->lParam);
        if (!pos || (pos->flags & SWP_NOSIZE))
            return false;

        MONITORINFO monitorInfo = {};
        monitorInfo.cbSize = sizeof(monitorInfo);
        const HMONITOR monitor = MonitorFromWindow(msg->hwnd,
                                                   MONITOR_DEFAULTTONEAREST);
        if (!GetMonitorInfoW(monitor, &monitorInfo))
            return false;

        const RECT &bounds = monitorInfo.rcMonitor;
        pos->x = bounds.left;
        pos->y = bounds.top;
        pos->cx = bounds.right - bounds.left;
        pos->cy = bounds.bottom - bounds.top;
        return false;
    }

    case WM_NCHITTEST: {
        // 使用消息坐标以兼容触摸输入和负坐标的副屏。
        const QPoint localPos = qtLocalPos(msg->hwnd, m_owner, msg->lParam);
        return hitTestNonClientArea(localPos, result);
    }

    case WM_NCMOUSEMOVE:
        // 显式订阅离开消息，防止鼠标直接移出窗口后高亮残留。
        if (!m_ncMouseTracked) {
            TRACKMOUSEEVENT tracking = {};
            tracking.cbSize = static_cast<DWORD>(sizeof(tracking));
            tracking.dwFlags = TME_NONCLIENT | TME_LEAVE;
            tracking.hwndTrack = msg->hwnd;
            m_ncMouseTracked = TrackMouseEvent(&tracking) != FALSE;
        }
        updateMaximizeButtonHover(isMaximizeButtonPoint(
                                      qtLocalPos(msg->hwnd, m_owner, msg->lParam)));
        return false;

    case WM_MOUSEMOVE:
        // 捕获期间鼠标按客户区坐标投递。
        if (m_maximizePressed) {
            updateMaximizeButtonHover(isMaximizeButtonPoint(
                                          qtLocalPosFromClient(m_owner, msg->lParam)));
            return false;
        }
        updateMaximizeButtonHover(false);
        return false;

    case WM_NCMOUSELEAVE:
        m_ncMouseTracked = false;
        updateMaximizeButtonHover(false);
        return false;

    case WM_NCLBUTTONDOWN:
        if (msg->wParam == HTMAXBUTTON &&
                isMaximizeButtonPoint(qtLocalPos(msg->hwnd, m_owner, msg->lParam))) {
            // 吞掉系统按下消息后，必须自行捕获窗口外的松手。
            QPointer<FramelessWindow> guard(this);
            pressMaximizeButton();
            if (guard && m_maximizePressed)
                SetCapture(msg->hwnd);
            return true;
        }
        return false;

    case WM_NCLBUTTONUP:
        // 双击序列的第二次抬起没有对应的按下，也不能交给系统。
        if (msg->wParam == HTMAXBUTTON || m_maximizePressed) {
            if (m_maximizePressed)
                finishMaximizeButtonPress(qtLocalPos(msg->hwnd, m_owner, msg->lParam));
            return true;
        }
        return false;

    case WM_LBUTTONUP:
        if (m_maximizePressed) {
            finishMaximizeButtonPress(qtLocalPosFromClient(m_owner, msg->lParam));
            return true;
        }
        return false;

    case WM_CAPTURECHANGED:
        if (m_maximizePressed)
            cancelMaximizeButtonPress();
        return false;

    case WM_NCLBUTTONDBLCLK:
        // 双击只按第一次点击处理。
        if (msg->wParam == HTMAXBUTTON)
            return true;
        return false;

    case WM_SIZE:
        if (msg->wParam == SIZE_MAXIMIZED || msg->wParam == SIZE_RESTORED)
            syncMargins();
        // 最小化期间关闭了最大化语义的窗口，用户还原时系统会按记忆恢复成
        // 最大化：异步撤销。同步发送会让 Qt 先收到 SIZE_RESTORED 再处理
        // 外层 SIZE_MAXIMIZED，原生与 Qt 状态反而错位。
        if (msg->wParam == SIZE_MAXIMIZED && !canMaximize()
                && !m_owner->isFullScreen()) {
            PostMessageW(msg->hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
        }
        return false;

    case WM_DPICHANGED:
        if (m_owner->isMaximized() && !m_owner->isFullScreen()) {
            // Qt 尚未应用新屏幕的窗口矩形和 DPR，等两者同步后再测量。
            QTimer::singleShot(0, this, [this]() {
                if (m_owner)
                    syncMargins();
            });
        }
        return false;

    default:
        return false;
    }
}

struct NativeHook
{
    static LRESULT CALLBACK subclassProc(HWND hwnd, UINT message, WPARAM wParam,
                                         LPARAM lParam, UINT_PTR id,
                                         DWORD_PTR refData);
};

// 沿系统子类链转发，避免覆盖第三方后装的窗口过程。
// refData 指向 helper：handleWindowsMessage() 处理悬停相关消息时会同步发出
// maximizeButtonHoverChanged，接入方槽函数允许在此间销毁 helper。因此调用返回后
// 不得再解引用 self——下面唯一访问它的 WM_NCDESTROY 分支不会触发信号。
LRESULT CALLBACK NativeHook::subclassProc(HWND hwnd, UINT message, WPARAM wParam,
                                          LPARAM lParam, UINT_PTR id,
                                          DWORD_PTR refData)
{
    FramelessWindow *self = reinterpret_cast<FramelessWindow *>(refData);
    if (self) {
        MSG msg;
        msg.hwnd = hwnd;
        msg.message = message;
        msg.wParam = wParam;
        msg.lParam = lParam;
        msg.time = 0;
        msg.pt.x = 0;
        msg.pt.y = 0;

        FramelessWindow::NativeEventResult result = 0;
        if (self->handleWindowsMessage(&msg, &result))
            return static_cast<LRESULT>(result);
    }

    if (message == WM_NCDESTROY) {
        // 句柄销毁后允许在新的 HWND 上重新挂接。
        if (self && self->m_hookHwnd == hwnd)
            self->m_hookHwnd = nullptr;
        RemoveWindowSubclass(hwnd, &NativeHook::subclassProc, id);
    }

    return DefSubclassProc(hwnd, message, wParam, lParam);
}

// 同一窗口只允许一个 helper，重复应用样式不重复挂接。
void FramelessWindow::installNativeHook()
{
    if (!m_owner)
        return;

    HWND hwnd = reinterpret_cast<HWND>(m_owner->internalWinId());
    if (!hwnd)
        return;

    void *const existing = GetPropW(hwnd, L"WinFrameless.Instance");
    if (existing && existing != static_cast<void *>(this)) {
        qWarning("FramelessWindow::installNativeHook: 该窗口已被另一个 "
                 "FramelessWindow 接管，本次挂接被忽略。");
        return;
    }

    if (m_hookHwnd == hwnd)
        return;

    m_hookHwnd = hwnd;
    // 旧句柄的鼠标跟踪登记已经失效。
    m_ncMouseTracked = false;
    SetPropW(hwnd, L"WinFrameless.Instance", this);

    if (!SetWindowSubclass(hwnd, &NativeHook::subclassProc,
                           kWinFramelessSubclassId,
                           reinterpret_cast<DWORD_PTR>(this))) {
        RemovePropW(hwnd, L"WinFrameless.Instance");
        m_hookHwnd = nullptr;
    }
}

// 卸载只移除本库的登记，保留其他组件的子类链。
void FramelessWindow::uninstallNativeHook()
{
    HWND hwnd = reinterpret_cast<HWND>(m_hookHwnd);
    m_hookHwnd = nullptr;
    if (!hwnd || !IsWindow(hwnd))
        return;

    RemoveWindowSubclass(hwnd, &NativeHook::subclassProc,
                         kWinFramelessSubclassId);
    RemovePropW(hwnd, L"WinFrameless.Instance");
}

#endif // Q_OS_WIN

} // namespace winframeless
