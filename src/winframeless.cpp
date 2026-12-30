#include "winframeless_p.h"
#include "winframeless_titlebar.h"

#include <QAbstractButton>
#include <QDebug>
#include <QEvent>
#include <QSignalBlocker>
#include <QTimer>
#include <QWidget>

namespace winframeless {

// 两种接入方式都由 owner 持有，install() 可据此复用已有实例。
FramelessWindow::FramelessWindow(QWidget *owner) :
    QObject(owner),
    m_owner(owner),
    m_titleBarState(QSharedPointer<TitleBarState>::create()),
    m_borderWidth(4),
    m_resizable(true),
    m_aeroEnabled(true),
    m_autoDetectDragWidgets(true),
    m_maximizedMarginsApplied(false),
    m_marginsCaptured(false),
    m_maximizeHovered(false),
    m_maximizePressed(false),
    m_ncMouseTracked(false),
    m_windowFlagWarned(false),
    m_frames()
{
    static_assert(sizeof(m_titleBarState) == sizeof(QPointer<QWidget>)
                  && alignof(QSharedPointer<TitleBarState>) == alignof(QPointer<QWidget>),
                  "Title bar state must preserve the previous member layout");
    // Qt 5.9 在 QT_NO_DEBUG 下把 Q_ASSERT 展开为包含常量条件的循环，
    // MSVC /W4 会报 C4127；Release 下直接跳过断言即可。
#ifndef QT_NO_DEBUG
    Q_ASSERT(owner);
#endif
    if (!owner)
        return;

    owner->installEventFilter(this);
}

// 析构期间不再发出悬停信号，宿主可能已经释放了界面。
FramelessWindow::~FramelessWindow()
{
    const QSignalBlocker blocker(this);
    if (TitleBar *bar = qobject_cast<TitleBar *>(m_titleBar.data()))
        bar->setMaximizeButtonHovered(false);
    cancelMaximizeButtonPress();

#ifdef Q_OS_WIN
    uninstallNativeHook();
#endif
    if (m_owner)
        m_owner->removeEventFilter(this);
}

// 窗口显示后再改标志可能重建句柄，只能复用已正确接入的实例。
FramelessWindow *FramelessWindow::install(QWidget *window)
{
    if (!window)
        return nullptr;

    FramelessWindow *existing =
            window->findChild<FramelessWindow *>(QString(), Qt::FindDirectChildrenOnly);

    if (window->isVisible()) {
        if (existing) {
            if (!window->windowFlags().testFlag(Qt::FramelessWindowHint)) {
                qWarning("winframeless::FramelessWindow::install: 窗口已有实例但缺少"
                         "无边框标志，请在 show() 前设置 Qt::FramelessWindowHint。");
                return nullptr;
            }
            return existing;
        }
        qWarning("winframeless::FramelessWindow::install: 窗口已显示，"
                 "必须在 show() 之前调用；本次调用被忽略。");
        return nullptr;
    }

    const Qt::WindowFlags flags = window->windowFlags();
    Qt::WindowFlags updated = flags | Qt::FramelessWindowHint | Qt::WindowSystemMenuHint;
    // 带父控件的普通 QWidget 需要先提升为顶层窗口。
    if (!window->isWindow())
        updated |= Qt::Window;

    if (updated != flags)
        window->setWindowFlags(updated);

    if (existing)
        return existing;

    return new FramelessWindow(window);
}

// 普通标题栏保留显式按钮，内置标题栏自动注册自己的按钮。
void FramelessWindow::attach(QWidget *titleBar)
{
    // setTitleBar / bindMaximizeButton 内的悬停复位信号允许槽同步销毁本对象。
    QPointer<FramelessWindow> guard(this);
    setTitleBar(titleBar);
    if (!guard)
        return;
    if (TitleBar *bar = qobject_cast<TitleBar *>(titleBar))
        bindMaximizeButton(bar->maximizeButton(), true);
    if (!guard)
        return;
    apply();
}

// 两参形式允许显式传入 nullptr 清除按钮。
void FramelessWindow::attach(QWidget *titleBar, QWidget *maximizeButton)
{
    QPointer<FramelessWindow> guard(this);
    setTitleBar(titleBar);
    if (!guard)
        return;
    setMaximizeButton(maximizeButton);
    if (!guard)
        return;
    apply();
}

// 仅内置标题栏由库同步最大化按钮的可用状态。
void FramelessWindow::syncTitleBarMaximizeState()
{
    if (TitleBar *bar = qobject_cast<TitleBar *>(m_titleBar.data()))
        bar->setMaximizeEnabled(canMaximize());
}

void FramelessWindow::setAutoDetectDragWidgets(bool enabled)
{
    m_autoDetectDragWidgets = enabled;
}

// 禁用缩放会一并取消最大化能力。
void FramelessWindow::setResizable(bool resizable)
{
    QPointer<FramelessWindow> guard(this);
    m_resizable = resizable;
    if (!canMaximize()) {
        cancelMaximizeButtonPress();
        if (!guard)
            return;
        // SC_RESTORE 同步进入窗口过程链与用户 nativeEvent，期间本对象也可能被销毁。
        restoreIfCannotMaximize();
        if (!guard)
            return;
    }
    // setWindowFlags 重建句柄（WinIdChange）与 setEnabled（EnabledChange）同样会
    // 同步进入外部回调；canMaximize() 为 true 时上面没有进入守卫块，这里也要校验。
    syncMaximizeButtonHint();
    if (!guard)
        return;
    syncTitleBarMaximizeState();
    if (!guard)
        return;
    applyNativeStyle();
}

void FramelessWindow::setResizeBorderWidth(int width)
{
    m_borderWidth = qMax(1, width);
}

// 更换时只撤销本库创建的连接，保留接入方的信号绑定。
void FramelessWindow::setTitleBar(QWidget *titleBar)
{
    if (m_titleBar.data() == titleBar)
        return;

    if (titleBar && m_owner && titleBar != m_owner
            && titleBar->window() != m_owner.data()) {
        qWarning("FramelessWindow::setTitleBar: 标题栏必须是宿主窗口内的控件，"
                 "否则命中测试不会生效。");
    }

    disconnect(m_titleBarState->hoverConnection);
    disconnect(m_titleBarState->maximizeConnection);
    if (TitleBar *oldBar = qobject_cast<TitleBar *>(m_titleBar.data()))
        oldBar->setMaximizeButtonHovered(false);

    QPointer<FramelessWindow> guard(this);
    if (m_titleBarState->automaticButton)
        bindMaximizeButton(nullptr, false);
    if (!guard)
        return;

    // state 引用在确认 this 存活后再取，不跨信号发射点持有。
    TitleBarState &state = *m_titleBarState;
    m_titleBar = titleBar;
    m_dragWidgets.clear();

    if (TitleBar *bar = qobject_cast<TitleBar *>(titleBar)) {
        state.hoverConnection = connect(this, &FramelessWindow::maximizeButtonHoverChanged,
                                        bar, [this](bool hovered) {
            // 标题栏析构期间子按钮仍可能发出 destroyed；手动改绑最大化按钮后内置
            // 按钮不再是悬停对象，不能把当前按钮的高亮串到它上面。
            if (TitleBar *current = qobject_cast<TitleBar *>(m_titleBar.data()))
                if (current->maximizeButton() == m_maximizeButton)
                    current->setMaximizeButtonHovered(hovered);
        });
        state.maximizeConnection = connect(bar, &TitleBar::maximizeRequested,
                                           this, &FramelessWindow::toggleMaximized);
        syncTitleBarMaximizeState();
    }
}

QWidget *FramelessWindow::titleBar() const
{
    return m_titleBar.data();
}

// 显式拖动区域可以包含子控件，重复登记同一控件无效。
void FramelessWindow::addDragWidget(QWidget *widget)
{
    if (!widget)
        return;

    if (m_owner && widget->window() != m_owner.data()) {
        qWarning("FramelessWindow::addDragWidget: 控件不在宿主窗口内，"
                 "拖动命中不会生效。");
    }

    for (const QPointer<QWidget> &item : m_dragWidgets) {
        if (item.data() == widget)
            return;
    }
    m_dragWidgets.append(QPointer<QWidget>(widget));
}

// 显式绑定可独立于标题栏存在。
void FramelessWindow::setMaximizeButton(QWidget *button)
{
    bindMaximizeButton(button, false);
}

// 即使指针没变，显式指定原来的自动按钮也会改变其解绑规则。
void FramelessWindow::bindMaximizeButton(QWidget *button, bool automatic)
{
    m_titleBarState->automaticButton = automatic && button;
    if (m_maximizeButton.data() == button)
        return;

    if (button && m_owner && button->window() != m_owner.data()) {
        qWarning("FramelessWindow::setMaximizeButton: 按钮不在宿主窗口内，"
                 "HTMAXBUTTON 命中不会生效。");
    }

    disconnect(m_titleBarState->buttonDestroyedConnection);
    QPointer<FramelessWindow> guard(this);
    cancelMaximizeButtonPress();
    if (!guard)
        return;

    m_maximizeButton = button;
    if (button) {
        // QPointer 只会清空指针，不能代替捕获和悬停状态的清理。
        m_titleBarState->buttonDestroyedConnection = connect(button, &QObject::destroyed, this, [this]() {
            m_maximizeButton.clear();
            m_titleBarState->automaticButton = false;
            cancelMaximizeButtonPress();
        });
    }
}

QWidget *FramelessWindow::maximizeButton() const
{
    return m_maximizeButton.data();
}

// 关闭 Aero 后同步取消系统和标题栏的最大化能力。
void FramelessWindow::setAeroEnabled(bool enabled)
{
    QPointer<FramelessWindow> guard(this);
    m_aeroEnabled = enabled;
    if (!canMaximize()) {
        cancelMaximizeButtonPress();
        if (!guard)
            return;
        // 同 setResizable：同步 SC_RESTORE 期间本对象可能被销毁。
        restoreIfCannotMaximize();
        if (!guard)
            return;
    }
    // 同 setResizable：setWindowFlags 与 setEnabled 的同步回调可销毁本对象。
    syncMaximizeButtonHint();
    if (!guard)
        return;
    syncTitleBarMaximizeState();
    if (!guard)
        return;
    applyNativeStyle();
}

void FramelessWindow::apply()
{
    applyNativeStyle();
}

// 仅在显示前同步 Qt 标志，已显示窗口由原生样式接管。
void FramelessWindow::syncMaximizeButtonHint()
{
    if (!m_owner)
        return;

    if (m_owner->isVisible())
        return;

    const bool enabled = m_resizable && m_aeroEnabled;
    Qt::WindowFlags flags = m_owner->windowFlags();
    Qt::WindowFlags updatedFlags = flags;

    if (enabled)
        updatedFlags |= Qt::WindowMaximizeButtonHint;
    else
        updatedFlags &= ~Qt::WindowMaximizeButtonHint;

    if (updatedFlags == flags)
        return;

    m_owner->setWindowFlags(updatedFlags);
}

// 与原生 WS_MAXIMIZEBOX 的开关条件保持一致。
bool FramelessWindow::canMaximize() const
{
    return m_resizable && m_aeroEnabled;
}

// 系统接管非客户区后，只有悬停状态改变时才通知自绘控件。
void FramelessWindow::updateMaximizeButtonHover(bool inside)
{
    if (!m_maximizeButton)
        inside = false;

    if (m_maximizeHovered == inside)
        return;
    m_maximizeHovered = inside;
    emit maximizeButtonHoverChanged(inside);
}

// 触摸输入可能没有前置移动消息，按下时也要建立悬停状态。
void FramelessWindow::pressMaximizeButton()
{
    m_maximizePressed = true;
    if (QAbstractButton *button = qobject_cast<QAbstractButton *>(m_maximizeButton.data()))
        button->setDown(true);
    updateMaximizeButtonHover(true);
}

// 按钮位置和遮挡可能已变化，以松手时的坐标重新判断。
void FramelessWindow::finishMaximizeButtonPress(const QPoint &windowPos)
{
    // 悬停回调可能销毁 helper 或换键，保留按压标志让取消路径能释放捕获。
    QPointer<FramelessWindow> guard(this);
    updateMaximizeButtonHover(isMaximizeButtonPoint(windowPos));
    if (!guard || !m_maximizePressed)
        return;

    m_maximizePressed = false;
    releaseMaximizeButton();
    releaseMouseCapture();
}

// 换键或销毁时也可能只有悬停，没有按压。
void FramelessWindow::cancelMaximizeButtonPress()
{
    // releaseMouseCapture() 释放捕获时 Qt 可能同步派发 Leave 事件触发外部代码。
    QPointer<FramelessWindow> guard(this);
    if (m_maximizePressed) {
        m_maximizePressed = false;
        if (QAbstractButton *button = qobject_cast<QAbstractButton *>(m_maximizeButton.data()))
            button->setDown(false);
        releaseMouseCapture();
    }
    if (!guard)
        return;
    updateMaximizeButtonHover(false);
}

// 等原生消息处理结束再触发点击，避免干扰 Qt 的窗口状态同步。
void FramelessWindow::releaseMaximizeButton()
{
    QWidget *target = m_maximizeButton.data();
    if (!target)
        return;

    if (QAbstractButton *button = qobject_cast<QAbstractButton *>(target))
        button->setDown(false);

    if (!m_maximizeHovered)
        return;

    if (qobject_cast<QAbstractButton *>(target)) {
        QMetaObject::invokeMethod(target, "click", Qt::QueuedConnection);
    } else {
        // 按钮可能比 helper 存活更久。
        QPointer<FramelessWindow> self(this);
        QTimer::singleShot(0, target, [self]() {
            if (self)
                self->toggleMaximized();
        });
    }
}

// 状态变化可能移动按钮，即使鼠标没有移动也要复位高亮。
void FramelessWindow::handleWindowStateChange()
{
    if (!m_owner)
        return;

    QPointer<FramelessWindow> guard(this);
    updateMaximizeButtonHover(false);
    if (!guard)
        return;

    if (!m_owner->isFullScreen()) {
#ifdef Q_OS_WIN
        // 退出全屏后补应用被 Qt 临时样式覆盖的设置。
        if (m_fullscreenStyleSkipped)
            applyNativeStyle();
#endif
        return;
    }

    syncMargins();
}

// 首次显示和句柄重建后都需要恢复原生样式。
void FramelessWindow::handleEvent(QEvent *event)
{
    if (!event)
        return;

    switch (event->type()) {
    case QEvent::WindowStateChange:
        handleWindowStateChange();
        break;
    case QEvent::Hide:
        // 代码路径隐藏窗口时系统不会补发 WM_NCMOUSELEAVE：悬停高亮与跟踪
        // 登记都要复位，否则重新显示后会残留高亮，或收不到下一次离开消息。
        // 成员先清完再发悬停信号：槽函数可能同步销毁本对象。
#ifdef Q_OS_WIN
        m_ncMouseTracked = false;
#endif
        updateMaximizeButtonHover(false);
        break;
    case QEvent::WinIdChange:
    case QEvent::Show:
        if (event->type() == QEvent::Show && !m_windowFlagWarned && m_owner
                && !m_owner->isWindow()) {
            m_windowFlagWarned = true;
            qWarning("winframeless: owner 不是顶层窗口。QWidget 派生宿主需添加 "
                     "Qt::Window 标志，否则无边框效果不会生效。");
        }
        apply();
        break;
    default:
        break;
    }
}

// 只观察宿主事件，保留 Qt 默认派发。
bool FramelessWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_owner.data()) {
        QPointer<FramelessWindow> guard(this);
        handleEvent(event);
        if (!guard)
            return false;
    }
    return QObject::eventFilter(watched, event);
}

} // namespace winframeless
